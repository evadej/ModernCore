// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#include "d3d9_bridge.h"
#include "native_d3d9.h"
#include "d3d11_device9.h"
#include "font_atlas.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/samp_detect.h"
#include "../core/sentinel.h"
#include "../core/telemetry.h"
#include "../input/camera_1000hz.h"

#include <atomic>
#include <d3d9.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

namespace mc::gfx {

namespace {

using Direct3DCreate9Fn   = IDirect3D9 *(WINAPI *)(UINT);
using Direct3DCreate9ExFn = HRESULT(WINAPI *)(UINT, IDirect3D9Ex **);
using LoadLibraryAFn      = HMODULE(WINAPI *)(LPCSTR);
using GetProcAddressFn    = FARPROC(WINAPI *)(HMODULE, LPCSTR);
using D3DXLoadSurfFn      = HRESULT(WINAPI *)(IDirect3DSurface9 *, const PALETTEENTRY *, const RECT *,
                                              IDirect3DSurface9 *, const PALETTEENTRY *, const RECT *,
                                              DWORD, D3DCOLOR);
using D3DXFilterTexFn     = HRESULT(WINAPI *)(IDirect3DBaseTexture9 *, const PALETTEENTRY *, UINT, DWORD);

using D3D9PresentFn       = HRESULT(STDMETHODCALLTYPE *)(IDirect3DDevice9 *, CONST RECT *, CONST RECT *, HWND, CONST RGNDATA *);
using D3D9ResetFn         = HRESULT(STDMETHODCALLTYPE *)(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);
using D3D9EndSceneFn      = HRESULT(STDMETHODCALLTYPE *)(IDirect3DDevice9 *);

struct LdrUnicodeString {
	USHORT Length;
	USHORT MaximumLength;
	PWSTR  Buffer;
};

struct LdrDllLoadedData {
	ULONG                    Flags;
	const LdrUnicodeString  *FullDllName;
	const LdrUnicodeString  *BaseDllName;
	PVOID                    DllBase;
	ULONG                    SizeOfImage;
};

union LdrDllNotificationData {
	LdrDllLoadedData Loaded;
	LdrDllLoadedData Unloaded;
};

constexpr ULONG kLdrDllNotificationLoaded = 1u;
using LdrDllNotifyCallback = VOID(CALLBACK *)(ULONG, const LdrDllNotificationData *, PVOID);
using LdrRegisterDllNotificationFn = LONG(NTAPI *)(ULONG, LdrDllNotifyCallback, PVOID, PVOID *);
using LdrUnregisterDllNotificationFn = LONG(NTAPI *)(PVOID);

Direct3DCreate9Fn   g_origDirect3DCreate9 = nullptr;
Direct3DCreate9ExFn g_fnDirect3DCreate9Ex = nullptr;
LoadLibraryAFn      g_origIatLoadLibraryA = nullptr;
GetProcAddressFn   g_origIatGetProcAddr  = nullptr;
constexpr size_t   kMaxD3dxSurfSlots = 8u;
HMODULE            g_hookedSurfMods[kMaxD3dxSurfSlots] = {};
D3DXLoadSurfFn     g_origD3DXLoadSurf[kMaxD3dxSurfSlots] = {};
D3DXFilterTexFn    g_origD3DXFilterTex[kMaxD3dxSurfSlots] = {};
size_t             g_hookedSurfCount = 0;
std::atomic<HMODULE> g_pinnedD3D9       { nullptr };
volatile LONG        g_d3d9HookStarted  = 0;
std::atomic<bool>    g_d3d9Hooked       { false };
std::atomic<bool>    g_d3d9Incompatible { false };
std::atomic<bool>    g_loggedNonSysSkip { false };
std::atomic<bool>    g_loggedRedirect   { false };
PVOID                g_ldrNotifyCookie  = nullptr;

constexpr uint32_t kD3dxQueueCap = 16u;
HMODULE               g_d3dxQueue[kD3dxQueueCap] = {};
std::atomic<uint32_t> g_d3dxQueueTail{0};
uint32_t              g_d3dxQueueHead = 0;

void FlushPendingD3DX9Hooks();

// [SimThread -> WndProc/D3DX] No lock is held across a callback or a COM release.
std::atomic<ProxyD3D11Device9 *> g_mainDevice{ nullptr };
std::atomic<bool> g_mainSlotBusy{ false }; // Includes creation and teardown, which both pump messages.
SRWLOCK g_mainLock = SRWLOCK_INIT;

struct MainDeviceRef {
	ProxyD3D11Device9 *dev;

	MainDeviceRef()
	{
		AcquireSRWLockShared(&g_mainLock);
		dev = g_mainDevice.load(std::memory_order_acquire);
		if (dev && !dev->TryAddRef()) dev = nullptr;
		ReleaseSRWLockShared(&g_mainLock);
	}
	MainDeviceRef(const MainDeviceRef &) = delete;
	MainDeviceRef &operator=(const MainDeviceRef &) = delete;
	void Reset()
	{
		if (dev) dev->Release();
		dev = nullptr;
	}
	~MainDeviceRef() { Reset(); }
};

NativeD3D9State    g_native{};
NativeReadyFn      g_onNativeReady = nullptr;
NativeReadyFn      g_rebindNativeWindow = nullptr;
DeviceReadyFn      g_onDeviceReady       = nullptr;
WndProcFilterFn    g_wndProcFilter       = nullptr;
HWND               g_hookedHwnd          = nullptr;
WNDPROC            g_prevWndProc         = nullptr;
bool               g_wndProcUnicode      = false;

bool               g_detourBridgeInit    = false;
D3D9PresentFn      g_d3d9PresentEntry    = nullptr;
D3D9ResetFn        g_d3d9ResetEntry      = nullptr;
D3D9EndSceneFn     g_d3d9EndSceneEntry   = nullptr;
D3D9PresentFn      g_origD3D9Present     = nullptr;
D3D9ResetFn        g_origD3D9Reset       = nullptr;
D3D9EndSceneFn     g_origD3D9EndScene    = nullptr;
void              *g_origPresentAfter    = nullptr;
void              *g_origResetAfter      = nullptr;
void              *g_origEndSceneAfter   = nullptr;
void              *g_origEndSceneSeh     = nullptr;

// Preserve frame pointer so Microsoft Detours / MinHook can chain cleanly above us.
#pragma optimize("y", off)
__declspec(noinline) HRESULT STDMETHODCALLTYPE BottomPresent(
	IDirect3DDevice9 *dev, CONST RECT *pSrc, CONST RECT *pDst, HWND hWnd, CONST RGNDATA *pDirty)
{
	if (auto *primary = g_mainDevice.load(std::memory_order_acquire); primary && dev == primary) {
		if (g_d3dxQueueTail.load(std::memory_order_acquire) != g_d3dxQueueHead)
			FlushPendingD3DX9Hooks();
		return primary->PresentInternal();
	}
	return g_origD3D9Present ? g_origD3D9Present(dev, pSrc, pDst, hWnd, pDirty) : D3DERR_INVALIDCALL;
}

__declspec(noinline) HRESULT STDMETHODCALLTYPE BottomReset(IDirect3DDevice9 *dev, D3DPRESENT_PARAMETERS *pPP)
{
	if (auto *primary = g_mainDevice.load(std::memory_order_acquire); primary && dev == primary)
		return primary->ResetInternal(pPP);
	return g_origD3D9Reset ? g_origD3D9Reset(dev, pPP) : D3DERR_INVALIDCALL;
}

__declspec(noinline) HRESULT STDMETHODCALLTYPE BottomEndScene(IDirect3DDevice9 *dev)
{
	if (auto *primary = g_mainDevice.load(std::memory_order_acquire); primary && dev == primary)
		return primary->EndSceneInternal();
	return g_origD3D9EndScene ? g_origD3D9EndScene(dev) : D3DERR_INVALIDCALL;
}
#pragma optimize("", on)

bool __stdcall IsMainProxyDevice(IDirect3DDevice9 *dev)
{
	return dev && dev == g_mainDevice.load(std::memory_order_acquire);
}

__declspec(naked) void BottomPresentAfterFrame()
{
	__asm {
		push eax
		push ecx
		push edx
		push dword ptr [ebp + 8]
		call IsMainProxyDevice
		test al, al
		pop edx
		pop ecx
		pop eax
		jnz ours
		jmp dword ptr [g_origPresentAfter]
	ours:
		mov esp, ebp
		pop ebp
		jmp BottomPresent
	}
}

__declspec(naked) void BottomResetAfterFrame()
{
	__asm {
		push eax
		push ecx
		push edx
		push dword ptr [ebp + 8]
		call IsMainProxyDevice
		test al, al
		pop edx
		pop ecx
		pop eax
		jnz ours
		jmp dword ptr [g_origResetAfter]
	ours:
		mov esp, ebp
		pop ebp
		jmp BottomReset
	}
}

__declspec(naked) void BottomEndSceneAfterFrame()
{
	__asm {
		push eax
		push ecx
		push edx
		push dword ptr [ebp + 8]
		call IsMainProxyDevice
		test al, al
		pop edx
		pop ecx
		pop eax
		jnz ours
		jmp dword ptr [g_origEndSceneAfter]
	ours:
		mov esp, ebp
		pop ebp
		jmp BottomEndScene
	}
}

__declspec(naked) void BottomEndSceneAfterSeh()
{
	__asm {
		push eax
		push ecx
		push edx
		push dword ptr [esp + 20]
		call IsMainProxyDevice
		test al, al
		pop edx
		pop ecx
		pop eax
		jnz ours
		jmp dword ptr [g_origEndSceneSeh]
	ours:
		add esp, 4
		jmp BottomEndScene
	}
}

size_t MeasurePostFrameLen(const uint8_t *q)
{
	size_t off = 0;
	while (off < 5) {
		const uint8_t b = q[off];
		if (b >= 0x50 && b <= 0x57)                                              off += 1;
		else if (b == 0x83 && (q[off + 1] == 0xE4 || q[off + 1] == 0xEC))       off += 3;
		else if (b == 0x81 && q[off + 1] == 0xEC)                               off += 6;
		else if (b == 0x6A)                                                      off += 2;
		else if (b == 0x68)                                                      off += 5;
		else if (b == 0x8B && (q[off + 1] == 0x75 || q[off + 1] == 0x7D ||
		                       q[off + 1] == 0x5D || q[off + 1] == 0x45))       off += 3;
		else return 0;
		if (off > 12) return 0;
	}
	return off;
}

bool HookBottomAfterE9Frame(void *fnEntry, void *nakedStub, void **origOut)
{
	auto *p = reinterpret_cast<uint8_t *>(fnEntry);
	if (!p || p[0] != 0xE9) return false;
	uint8_t *q = p + 5;
	const size_t copyLen = MeasurePostFrameLen(q);
	if (copyLen < 5) return false;

	auto *tramp = reinterpret_cast<uint8_t *>(
		VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	if (!tramp) return false;
	memcpy(tramp, q, copyLen);
	tramp[copyLen] = 0xE9;
	const int32_t back = static_cast<int32_t>(
		reinterpret_cast<uintptr_t>(q + copyLen) - reinterpret_cast<uintptr_t>(tramp + copyLen + 5));
	memcpy(tramp + copyLen + 1, &back, 4);
	FlushInstructionCache(GetCurrentProcess(), tramp, copyLen + 5);
	*origOut = tramp;

	uint8_t patch[16];
	memset(patch, 0x90, copyLen);
	patch[0] = 0xE9;
	const int32_t rel = static_cast<int32_t>(
		reinterpret_cast<uintptr_t>(nakedStub) - reinterpret_cast<uintptr_t>(q + 5));
	memcpy(patch + 1, &rel, 4);
	if (!PatchBytes(reinterpret_cast<uintptr_t>(q), nullptr, patch, copyLen)) {
		*origOut = nullptr;
		VirtualFree(tramp, 0, MEM_RELEASE);
		return false;
	}
	return true;
}

bool HookBottomAfterE9Seh(void *fnEntry, void *nakedStub, void **origOut)
{
	auto *p = reinterpret_cast<uint8_t *>(fnEntry);
	if (!p || p[0] != 0xE9) return false;
	uint8_t *q = p + 7;
	if (q[0] != 0xE8) return false;

	int32_t origRel = 0;
	memcpy(&origRel, q + 1, 4);
	const uintptr_t callTarget = reinterpret_cast<uintptr_t>(q + 5) + static_cast<intptr_t>(origRel);

	auto *tramp = reinterpret_cast<uint8_t *>(
		VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	if (!tramp) return false;
	tramp[0] = 0xE8;
	const int32_t newRel = static_cast<int32_t>(callTarget - reinterpret_cast<uintptr_t>(tramp + 5));
	memcpy(tramp + 1, &newRel, 4);
	tramp[5] = 0xE9;
	const int32_t back = static_cast<int32_t>(
		reinterpret_cast<uintptr_t>(q + 5) - reinterpret_cast<uintptr_t>(tramp + 10));
	memcpy(tramp + 6, &back, 4);
	FlushInstructionCache(GetCurrentProcess(), tramp, 10);
	*origOut = tramp;

	uint8_t patch[5] = { 0xE9 };
	const int32_t rel = static_cast<int32_t>(
		reinterpret_cast<uintptr_t>(nakedStub) - reinterpret_cast<uintptr_t>(q + 5));
	memcpy(patch + 1, &rel, 4);
	if (!PatchBytes(reinterpret_cast<uintptr_t>(q), nullptr, patch, 5)) {
		*origOut = nullptr;
		VirtualFree(tramp, 0, MEM_RELEASE);
		return false;
	}
	return true;
}

void InstallDetourBridge(IDirect3D9 *realD3D, UINT adapter, D3DDEVTYPE devType)
{
	if (g_detourBridgeInit || !realD3D) return;
	g_detourBridgeInit = true;

	HWND probeHwnd = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr);
	if (!probeHwnd) return;

	D3DPRESENT_PARAMETERS pp{};
	pp.Windowed         = TRUE;
	pp.SwapEffect       = D3DSWAPEFFECT_DISCARD;
	pp.BackBufferFormat = D3DFMT_A8R8G8B8;
	pp.BackBufferWidth  = 1;
	pp.BackBufferHeight = 1;
	pp.hDeviceWindow    = probeHwnd;

	IDirect3DDevice9 *probeDev = nullptr;
	if (SUCCEEDED(realD3D->CreateDevice(adapter, devType, probeHwnd,
	                                    D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
	                                    &pp, &probeDev)) && probeDev) {
		uintptr_t imgStart = 0, imgEnd = 0;
		HMODULE sysD3d9 = g_pinnedD3D9.load(std::memory_order_acquire);
		if (!sysD3d9) sysD3d9 = FindLoadedSystemModule(L"d3d9.dll");
		if (GetModuleImageRange(sysD3d9, imgStart, imgEnd)) {
			void **vt = *reinterpret_cast<void ***>(probeDev);
			auto inImg = [&](void *addr) {
				const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
				return a >= imgStart && a + 16u <= imgEnd;
			};
			auto hookSlot = [&](void *fn, void *bottomFn, void *afterFrameFn, void *afterSehFn,
			                    void **entryOut, void **origOut, void **afterOut, void **sehOut) -> bool {
				if (!inImg(fn)) return false;
				auto *b = reinterpret_cast<uint8_t *>(fn);
				if (b[0] != 0xE9) {
					void *tramp = nullptr;
					if (PatchBottomInlineJump(fn, bottomFn, &tramp)) {
						*entryOut = fn;
						*origOut  = tramp;
						return true;
					}
					return false;
				}
				if (afterSehFn && sehOut && HookBottomAfterE9Seh(fn, afterSehFn, sehOut)) {
					*entryOut = fn;
					*origOut  = *sehOut;
					return true;
				}
				if (afterFrameFn && afterOut && HookBottomAfterE9Frame(fn, afterFrameFn, afterOut)) {
					*entryOut = fn;
					*origOut  = *afterOut;
					return true;
				}
				return false;
			};

			const bool okP = hookSlot(vt[17], reinterpret_cast<void *>(&BottomPresent),
			                          reinterpret_cast<void *>(&BottomPresentAfterFrame), nullptr,
			                          reinterpret_cast<void **>(&g_d3d9PresentEntry),
			                          reinterpret_cast<void **>(&g_origD3D9Present),
			                          &g_origPresentAfter, nullptr);
			const bool okR = hookSlot(vt[16], reinterpret_cast<void *>(&BottomReset),
			                          reinterpret_cast<void *>(&BottomResetAfterFrame), nullptr,
			                          reinterpret_cast<void **>(&g_d3d9ResetEntry),
			                          reinterpret_cast<void **>(&g_origD3D9Reset),
			                          &g_origResetAfter, nullptr);
			const bool okE = hookSlot(vt[42], reinterpret_cast<void *>(&BottomEndScene),
			                          reinterpret_cast<void *>(&BottomEndSceneAfterFrame),
			                          reinterpret_cast<void *>(&BottomEndSceneAfterSeh),
			                          reinterpret_cast<void **>(&g_d3d9EndSceneEntry),
			                          reinterpret_cast<void **>(&g_origD3D9EndScene),
			                          &g_origEndSceneAfter, &g_origEndSceneSeh);
			LogInfo("D3D9Bridge: detour chain ready (Present=%d Reset=%d EndScene=%d)",
			        okP ? 1 : 0, okR ? 1 : 0, okE ? 1 : 0);
		}
		probeDev->Release();
	}
	DestroyWindow(probeHwnd);
}

constexpr UINT kMsgDeferResize   = WM_APP + 0x4D1u;
constexpr UINT kMsgDeferRestore  = WM_APP + 0x4D2u;
constexpr UINT kMsgDeferMinimize = WM_APP + 0x4D3u;

bool IsGtaMainWindow(HWND hwnd, const D3DPRESENT_PARAMETERS *pPP)
{
	if (!hwnd || !IsWindow(hwnd)) return false;
	DWORD wndPid = 0;
	const DWORD wndTid = GetWindowThreadProcessId(hwnd, &wndPid);
	if (wndPid != GetCurrentProcessId() || wndTid != GetCurrentThreadId()) return false;
	if (pPP && ((pPP->BackBufferWidth > 0u && pPP->BackBufferWidth < 320u) ||
	            (pPP->BackBufferHeight > 0u && pPP->BackBufferHeight < 240u)))
		return false;
	char cls[64] = {};
	GetClassNameA(hwnd, cls, sizeof(cls));
	if (_stricmp(cls, "Grand theft auto San Andreas") == 0) return true;
	if (!IsWindowVisible(hwnd)) return false;
	RECT rc{}; GetClientRect(hwnd, &rc);
	return (rc.right - rc.left) >= 320 && (rc.bottom - rc.top) >= 240;
}

constexpr wchar_t kPreviousProc[] = L"ModernCore.D3D9.PreviousWndProc";

LRESULT CALLBACK hkGameWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	MainDeviceRef ref;
	auto *device = ref.dev;
	const bool active = device && hwnd == g_hookedHwnd;
	const bool unicode = active ? g_wndProcUnicode : IsWindowUnicode(hwnd) != FALSE;
	const auto previous = active ? g_prevWndProc : reinterpret_cast<WNDPROC>(GetPropW(hwnd, kPreviousProc));
	static thread_local int t_depth = 0;
	if (!previous || t_depth > 8)
		return unicode ? DefWindowProcW(hwnd, msg, wParam, lParam)
		                        : DefWindowProcA(hwnd, msg, wParam, lParam);

	struct DepthGuard { int &d; DepthGuard(int &x) : d(x) { ++d; } ~DepthGuard() { --d; } } dg(t_depth);

	if (!active) {
		ref.Reset();
		return unicode ? CallWindowProcW(previous, hwnd, msg, wParam, lParam)
		               : CallWindowProcA(previous, hwnd, msg, wParam, lParam);
	}

	if (msg == WM_DESTROY || msg == WM_NCDESTROY)
		LogMarkShutdown();

	if (msg == kMsgDeferResize && device) {
		device->OnWindowResized(static_cast<UINT>(wParam), static_cast<UINT>(lParam));
		return 0;
	}
	if (msg == kMsgDeferRestore && device) { device->OnWindowRestored(static_cast<uint32_t>(wParam)); return 0; }
	if (msg == kMsgDeferUserWindow && device) { device->PlaceUserWindow(); return 0; }
	if (msg == kMsgDeferMinimize && device) {
		const bool fsWin = device->IsFullscreenEmulated() || device->IsExclusiveFullscreenActive();
		const auto seq = static_cast<uint32_t>(wParam);
		const auto &focus = device->FocusState();
		if (fsWin && focus.IsCurrentDeactivation(seq)) {
			ClipCursor(nullptr);
			// A launcher may hide the HWND between posting and dispatch. SW_MINIMIZE would show it again.
			if (!IsWindowVisible(hwnd)) {
				if (device->NeedsDisplayRelease()) device->OnFullscreenDeactivated();
				return 0;
			}
			const LONG exSt = GetWindowLongA(hwnd, GWL_EXSTYLE);
			if ((exSt & WS_EX_APPWINDOW) == 0 || (exSt & WS_EX_TOOLWINDOW) != 0) SetWindowLongA(hwnd, GWL_EXSTYLE, (exSt & ~WS_EX_TOOLWINDOW) | WS_EX_APPWINDOW);
			device->OnFullscreenDeactivated();
			if ((GetWindowLongA(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
			if (focus.ShouldExecuteDeferredMinimize(seq, IsWindowVisible(hwnd) != FALSE) &&
			    (GetWindowLongA(hwnd, GWL_STYLE) & WS_CAPTION) == 0 && !IsIconic(hwnd)) {
				ShowWindow(hwnd, SW_MINIMIZE);
				device->EnsureTaskbarTab(hwnd, "DeferMin", true);
			}
		}
		return 0;
	}
	if (msg == WM_STYLECHANGING && lParam) {
		const bool keepDxgiFse = device && (device->IsInMainSwapOp() || device->IsExclusiveFullscreenActive());
		const bool userWin     = device && device->IsUserWindowed();
		auto *ss = reinterpret_cast<STYLESTRUCT *>(lParam);
		if (wParam == static_cast<WPARAM>(GWL_STYLE))
			ss->styleNew = SanitizeBorderlessWindowStyle(static_cast<uint32_t>(ss->styleNew), userWin, keepDxgiFse);
		else if (wParam == static_cast<WPARAM>(GWL_EXSTYLE))
			ss->styleNew = SanitizeBorderlessExStyle(static_cast<uint32_t>(ss->styleNew), keepDxgiFse);
	}
	if (msg == WM_SIZE && wParam != SIZE_MINIMIZED && device && !device->IsInMainSwapOp()) {
		const UINT w = LOWORD(lParam);
		const UINT h = HIWORD(lParam);
		if (w >= 64u && h >= 64u) PostMessageA(hwnd, kMsgDeferResize, w, h);
		else                      PostMessageA(hwnd, kMsgDeferUserWindow, 0, 0);
	} else if (msg == WM_ACTIVATEAPP && (!device || !device->IsInMainSwapOp())) {
		if (wParam) {
			const uint32_t actSeq = device ? device->OnWindowActivated() : 0u;
			RecordLifecycle(LifecycleEvent::AltTabIn);
			PostMessageA(hwnd, kMsgDeferRestore, static_cast<WPARAM>(actSeq), 0);
		} else {
			ClipCursor(nullptr);
			const uint32_t deactSeq = device ? device->OnWindowDeactivated() : 0u;
			const bool visible = IsWindowVisible(hwnd) != FALSE;
			if (device && visible) device->EnsureTaskbarTab(hwnd, "Deact", true);
			RecordLifecycle(LifecycleEvent::AltTabOut);
			const bool fsWin = device && (device->IsFullscreenEmulated() || device->IsExclusiveFullscreenActive());
			if (fsWin && (visible || device->NeedsDisplayRelease()) &&
			    (GetWindowLongA(hwnd, GWL_STYLE) & WS_CAPTION) == 0 && !IsIconic(hwnd))
				PostMessageA(hwnd, kMsgDeferMinimize, static_cast<WPARAM>(deactSeq), 0);
		}
	}

	if (msg == WM_SYSCOMMAND && (wParam & 0xFFF0u) == SC_KEYMENU) return 0; // Block Alt/F10 modal menu loop.
	if (msg == WM_MENUCHAR) return MAKELRESULT(0, MNC_CLOSE); if (msg == WM_SYSCHAR || msg == WM_SYSDEADCHAR) return 0;

	if (g_wndProcFilter && g_wndProcFilter(hwnd, msg, wParam, lParam))
		return (msg == WM_SETCURSOR) ? TRUE : 0;

	if (msg == WM_ERASEBKGND && device && device->CurrentFrameId() > 0)
		return 1;

	if (msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT && (!device || device->IsAppActive()) && GetForegroundWindow() == hwnd) {
		if (UiIsMenuOpen()) {
			SetCursor(LoadCursorA(nullptr, IDC_ARROW));
			return TRUE;
		}
		if (device && !device->IsD3DCursorVisible() && !mc::IsGtaInputLocked()) {
			// Suppress DefWindowProc's IDC_ARROW during gameplay (never gate on IsPadMouseBlocked).
			SetCursor(nullptr);
			return TRUE;
		}
	}

	if (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE && mc::IsGta10US()) {
		static const uint8_t kRadmirBadJmp[5] = { 0xE9, 0x1D, 0x00, 0x00, 0x00 };
		uint8_t curBytes[5] = {};
		// Radmir clientside.dll patches 0x00747FAA->JMP 0x00747FCC (skips 2 SetTimer args -> ESP+8 -> EIP=6) before subclassing WndProc.
		if (mc::SafeReadBytes(reinterpret_cast<const void *>(0x00747FAAu), curBytes, 5) && memcmp(curBytes, kRadmirBadJmp, 5) == 0)
			return unicode ? DefWindowProcW(hwnd, msg, wParam, lParam) : DefWindowProcA(hwnd, msg, wParam, lParam);
	}

	if (device && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && msg != WM_MOUSEWHEEL && msg != WM_MOUSEHWHEEL)
		lParam = device->ScaleClientMouseLParam(hwnd, lParam);
	ref.Reset();
	return unicode ? CallWindowProcW(previous, hwnd, msg, wParam, lParam)
	                        : CallWindowProcA(previous, hwnd, msg, wParam, lParam);
}

void HookWindowOnce(HWND hwnd)
{
	if (!hwnd || hwnd == g_hookedHwnd) return;
	g_wndProcUnicode = IsWindowUnicode(hwnd) != FALSE;
	auto previous = reinterpret_cast<WNDPROC>(GetPropW(hwnd, kPreviousProc));
	if (!previous) {
		const auto hook = reinterpret_cast<LONG_PTR>(&hkGameWndProc);
		const auto prev = g_wndProcUnicode ? SetWindowLongPtrW(hwnd, GWLP_WNDPROC, hook)
		                                   : SetWindowLongPtrA(hwnd, GWLP_WNDPROC, hook);
		if (!prev || prev == hook) return;
		previous = reinterpret_cast<WNDPROC>(prev);
		if (!SetPropW(hwnd, kPreviousProc, reinterpret_cast<HANDLE>(previous))) {
			if (g_wndProcUnicode) SetWindowLongPtrW(hwnd, GWLP_WNDPROC, prev);
			else                  SetWindowLongPtrA(hwnd, GWLP_WNDPROC, prev);
			LogWarn("D3D9Bridge: could not preserve window procedure");
			return;
		}
	}
	g_prevWndProc = previous;
	g_hookedHwnd  = hwnd;
}

void UnhookGameWindow()
{
	const HWND hwnd = g_hookedHwnd;
	if (hwnd && IsWindow(hwnd)) {
		// A later subclass owns the top of the chain. Keep its forwarding path per HWND.
		const auto cur = g_wndProcUnicode ? GetWindowLongPtrW(hwnd, GWLP_WNDPROC) : GetWindowLongPtrA(hwnd, GWLP_WNDPROC);
		const auto prev = reinterpret_cast<LONG_PTR>(GetPropW(hwnd, kPreviousProc));
		if (prev && cur == reinterpret_cast<LONG_PTR>(&hkGameWndProc)) {
			const auto old = g_wndProcUnicode ? SetWindowLongPtrW(hwnd, GWLP_WNDPROC, prev)
			                                  : SetWindowLongPtrA(hwnd, GWLP_WNDPROC, prev);
			if (old) RemovePropW(hwnd, kPreviousProc);
		}
	}
	g_wndProcFilter = nullptr;
	g_hookedHwnd = nullptr;
	g_prevWndProc = nullptr;
}

class ProxyDirect3D9 final : public IDirect3D9 {
public:
	explicit ProxyDirect3D9(IDirect3D9 *real) : m_real(real) { if (m_real) m_real->AddRef(); }
	~ProxyDirect3D9() { if (m_real) m_real->Release(); }

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
	{
		if (!ppv) return E_POINTER;
		if (riid == IID_IUnknown || riid == IID_IDirect3D9) {
			*ppv = static_cast<IDirect3D9 *>(this);
			AddRef();
			return S_OK;
		}
		return m_real ? m_real->QueryInterface(riid, ppv) : E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
	ULONG STDMETHODCALLTYPE Release() override
	{
		const ULONG r = static_cast<ULONG>(InterlockedDecrement(&m_ref));
		if (r == 0) delete this;
		return r;
	}

	HRESULT STDMETHODCALLTYPE RegisterSoftwareDevice(void *p) override { return m_real->RegisterSoftwareDevice(p); }
	UINT    STDMETHODCALLTYPE GetAdapterCount() override { return m_real->GetAdapterCount(); }
	HRESULT STDMETHODCALLTYPE GetAdapterIdentifier(UINT a, DWORD f, D3DADAPTER_IDENTIFIER9 *id) override { return m_real->GetAdapterIdentifier(a, f, id); }
	UINT    STDMETHODCALLTYPE GetAdapterModeCount(UINT a, D3DFORMAT fmt) override { return m_real->GetAdapterModeCount(a, fmt); }
	HRESULT STDMETHODCALLTYPE EnumAdapterModes(UINT a, D3DFORMAT fmt, UINT m, D3DDISPLAYMODE *dm) override { return m_real->EnumAdapterModes(a, fmt, m, dm); }
	HRESULT STDMETHODCALLTYPE GetAdapterDisplayMode(UINT a, D3DDISPLAYMODE *dm) override { return m_real->GetAdapterDisplayMode(a, dm); }
	HRESULT STDMETHODCALLTYPE CheckDeviceType(UINT a, D3DDEVTYPE t, D3DFORMAT af, D3DFORMAT bf, BOOL w) override { return m_real->CheckDeviceType(a, t, af, bf, w); }
	HRESULT STDMETHODCALLTYPE CheckDeviceFormat(UINT a, D3DDEVTYPE t, D3DFORMAT af, DWORD u, D3DRESOURCETYPE rt, D3DFORMAT cf) override
	{
		if (g_cfg.nativeD3D9) return m_real->CheckDeviceFormat(a, t, af, u, rt, cf);
		switch (static_cast<uint32_t>(cf)) {
		case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: case D3DFMT_A8B8G8R8: case D3DFMT_X8B8G8R8:
		case D3DFMT_R5G6B5:   case D3DFMT_A1R5G5B5: case D3DFMT_X1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_X4R4G4B4: case D3DFMT_R8G8B8:
		case D3DFMT_A8:       case D3DFMT_L8:       case D3DFMT_A8L8:     case D3DFMT_L16:      case D3DFMT_G16R16:   case D3DFMT_A16B16G16R16:
		case D3DFMT_A2B10G10R10: case D3DFMT_V8U8:  case D3DFMT_Q8W8V8U8:
		case D3DFMT_R16F:     case D3DFMT_G16R16F:  case D3DFMT_A16B16G16R16F: case D3DFMT_R32F: case D3DFMT_G32R32F: case D3DFMT_A32B32G32R32F:
		case D3DFMT_DXT1:     case D3DFMT_DXT2:     case D3DFMT_DXT3:     case D3DFMT_DXT4:     case D3DFMT_DXT5:
		case MAKEFOURCC('A', 'T', 'I', '1'):        case MAKEFOURCC('A', 'T', 'I', '2'): if (u & D3DUSAGE_AUTOGENMIPMAP) return D3DERR_NOTAVAILABLE;
		case D3DFMT_D24S8:    case D3DFMT_D24X8:    case D3DFMT_D24X4S4:  case D3DFMT_D32:      case D3DFMT_D16:      case D3DFMT_D16_LOCKABLE: case MAKEFOURCC('I', 'N', 'T', 'Z'):
			return m_real->CheckDeviceFormat(a, t, af, u, rt, cf);
		default: {
			static uint32_t s_logCnt = 0u;
			if (s_logCnt < 8u) { ++s_logCnt; LogInfo("CheckDeviceFormat: rejected fmt=0x%X usage=0x%X rt=%u", static_cast<unsigned>(cf), static_cast<unsigned>(u), static_cast<unsigned>(rt)); }
			return D3DERR_NOTAVAILABLE;
		}
		}
	}
	HRESULT STDMETHODCALLTYPE CheckDeviceMultiSampleType(UINT a, D3DDEVTYPE t, D3DFORMAT sf, BOOL w, D3DMULTISAMPLE_TYPE ms, DWORD *ql) override { return m_real->CheckDeviceMultiSampleType(a, t, sf, w, ms, ql); }
	HRESULT STDMETHODCALLTYPE CheckDepthStencilMatch(UINT a, D3DDEVTYPE t, D3DFORMAT af, D3DFORMAT rf, D3DFORMAT df) override { return m_real->CheckDepthStencilMatch(a, t, af, rf, df); }
	HRESULT STDMETHODCALLTYPE CheckDeviceFormatConversion(UINT a, D3DDEVTYPE t, D3DFORMAT sf, D3DFORMAT tf) override { return m_real->CheckDeviceFormatConversion(a, t, sf, tf); }
	HRESULT STDMETHODCALLTYPE GetDeviceCaps(UINT a, D3DDEVTYPE t, D3DCAPS9 *c) override { HRESULT hr = m_real->GetDeviceCaps(a, t, c); if (!g_cfg.nativeD3D9 && SUCCEEDED(hr) && c) c->Caps2 |= D3DCAPS2_FULLSCREENGAMMA; return hr; }
	HMONITOR STDMETHODCALLTYPE GetAdapterMonitor(UINT a) override { return m_real->GetAdapterMonitor(a); }

	HRESULT STDMETHODCALLTYPE CreateDevice(UINT adapter, D3DDEVTYPE devType, HWND focusWnd, DWORD behavior,
	                                       D3DPRESENT_PARAMETERS *pPP, IDirect3DDevice9 **ppDev) override
	{
		if (!pPP || !ppDev) return D3DERR_INVALIDCALL;
		HWND targetWnd = focusWnd ? focusWnd : pPP->hDeviceWindow;

		// Pass hidden/background/tiny probe devices (SAMPFUNCS/MoonLoader/ModernFpsBoost/kiero) straight to native d3d9.dll.
		if (!IsGtaMainWindow(targetWnd, pPP) || SentinelLevel() == DegradeLevel::kL1PassiveSafe ||
		    g_mainSlotBusy.exchange(true, std::memory_order_acq_rel)) {
			return m_real->CreateDevice(adapter, devType, focusWnd, behavior, pPP, ppDev);
		}

		RecordLifecycle(LifecycleEvent::CreateDevice, pPP->BackBufferWidth, pPP->BackBufferHeight);
		if (g_cfg.nativeD3D9 || g_native.selected)
			return CreateNative(adapter, devType, focusWnd, behavior, pPP, ppDev, targetWnd);

		SentinelSetPhase("INIT_D3D11");
		auto *dev = new ProxyD3D11Device9(this, targetWnd, *pPP, adapter, devType, behavior);
		if (!dev->Initialize()) {
			const bool unsupported = dev->IsUnsupportedHardware();
			dev->Release();
			LogInfo("D3D9Bridge: %s -> native D3D9 fallback", unsupported ? "no FL 11.0" : "D3D11 initialization failed");
			return CreateNative(adapter, devType, focusWnd, behavior, pPP, ppDev, targetWnd);
		}
		InstallDetourBridge(m_real, adapter, devType);
		dev->SetDetourEntries(
			g_origD3D9Present  ? reinterpret_cast<void *>(g_d3d9PresentEntry)  : nullptr,
			g_origD3D9Reset    ? reinterpret_cast<void *>(g_d3d9ResetEntry)    : nullptr,
			g_origD3D9EndScene ? reinterpret_cast<void *>(g_d3d9EndSceneEntry) : nullptr);
		HookWindowOnce(targetWnd);
		g_mainDevice.store(dev, std::memory_order_release);
		FlushPendingD3DX9Hooks();
		if (g_onDeviceReady)
			g_onDeviceReady(dev);
		SentinelSetPhase("RUNNING_M4");
		LogInfo("Boot: D3D9 device and callbacks ready");
		*ppDev = dev;
		return D3D_OK;
	}

private:
	HRESULT CreateNative(UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
	                     D3DPRESENT_PARAMETERS *params, IDirect3DDevice9 **out, HWND hwnd)
	{
		// Hold the slot across reentrant window messages. A failed request may retry with different parameters.
		if (!g_native.selected) {
			g_native.selected = true;
			g_cfg.telemetry = g_cfg.autoHitchReport = false;
			SentinelSetPhase("INIT_D3D9");
		}
		*out = nullptr;
		const HRESULT hr = m_real->CreateDevice(adapter, type, focus, flags, params, out);
		switch (g_native.OnCreated(SUCCEEDED(hr), SUCCEEDED(hr) && *out != nullptr)) {
		case NativeAction::Install:
			SentinelSetPhase("RUNNING_D3D9");
			if (g_onNativeReady) g_onNativeReady(hwnd);
			break;
		case NativeAction::Rebind:
			if (g_rebindNativeWindow) g_rebindNativeWindow(hwnd);
			LogInfo("Native D3D9: device recreated, process hooks reused");
			break;
		case NativeAction::None:
			LogWarn("Native D3D9: CreateDevice did not return a device (hr=0x%08X)", static_cast<unsigned>(hr));
			break;
		}
		g_mainSlotBusy.store(false, std::memory_order_release);
		return hr;
	}

	volatile LONG m_ref = 1;
	IDirect3D9   *m_real;
};

IDirect3D9 *WINAPI hkDirect3DCreate9(UINT sdkVer)
{
	if (SentinelLevel() == DegradeLevel::kL1PassiveSafe || (IsGta10US() && sdkVer != 31u))
		return g_origDirect3DCreate9 ? g_origDirect3DCreate9(sdkVer) : nullptr;

	IDirect3D9 *real = nullptr;
	bool usedEx = false;
	// Always prefer plain IDirect3D9 so passive/fallback CreateDevice never hands an IDirect3DDevice9Ex
	// to RenderWare (D3D9Ex rejects D3DPOOL_MANAGED textures -> instant crash at 0x005DD97C).
	if (g_origDirect3DCreate9)
		real = g_origDirect3DCreate9(sdkVer);
	if (!real && g_fnDirect3DCreate9Ex) {
		IDirect3D9Ex *d3dEx = nullptr;
		if (SUCCEEDED(g_fnDirect3DCreate9Ex(D3D_SDK_VERSION, &d3dEx)) && d3dEx) {
			real   = d3dEx;
			usedEx = true;
		}
	}
	if (!real)
		return nullptr;

	LogInfo("D3D9Bridge: Direct3DCreate9(%u) intercepted (ex=%d)", sdkVer, usedEx ? 1 : 0);
	auto *proxy = new ProxyDirect3D9(real);
	real->Release();
	return proxy;
}

HRESULT DispatchD3DXLoadSurfaceFromSurface(size_t slot, IDirect3DSurface9 *dst, const PALETTEENTRY *dstPal, const RECT *dstR,
                                           IDirect3DSurface9 *src, const PALETTEENTRY *srcPal, const RECT *srcR,
                                           DWORD filter, D3DCOLOR colorKey)
{
	// Route GPU-resident RT/texture copies directly to GPU StretchRect (0 CPU readbacks / 0 Drain stalls).
	MainDeviceRef ref;
	if (g_cfg.d3dxGpuCopy && ref.dev && !dstPal && !srcPal &&
	    ref.dev->TryGpuLoadSurfaceFromSurface(dst, dstR, src, srcR, filter, colorKey)) {
		return D3D_OK;
	}
	ref.Reset();
	return g_origD3DXLoadSurf[slot] ? g_origD3DXLoadSurf[slot](dst, dstPal, dstR, src, srcPal, srcR, filter, colorKey)
	                                : D3DERR_INVALIDCALL;
}

HRESULT DispatchD3DXFilterTexture(size_t slot, IDirect3DBaseTexture9 *tex, const PALETTEENTRY *pal,
                                  UINT srcLevel, DWORD filter)
{
	MainDeviceRef ref;
	if (g_cfg.d3dxGpuCopy && ref.dev && tex && !pal && srcLevel == 0u &&
	    tex->GetType() == D3DRTYPE_TEXTURE) {
		auto *d11t = ref.dev->ValidateProxyTexture(static_cast<IDirect3DTexture9 *>(tex));
		if (d11t && d11t->CanGenerateMips() && d11t->FullSrv() && d11t->Levels() > 1u) {
			ref.dev->RecordGenerateMips(d11t, d11t->FullSrv());
			d11t->MarkAllMipsUploaded();
			return D3D_OK;
		}
	}
	ref.Reset();
	return g_origD3DXFilterTex[slot] ? g_origD3DXFilterTex[slot](tex, pal, srcLevel, filter)
	                                 : D3DERR_INVALIDCALL;
}

template <size_t Slot>
HRESULT WINAPI hkD3DXLoadSurfaceFromSurface(IDirect3DSurface9 *dst, const PALETTEENTRY *dstPal, const RECT *dstR,
                                            IDirect3DSurface9 *src, const PALETTEENTRY *srcPal, const RECT *srcR,
                                            DWORD filter, D3DCOLOR colorKey)
{
	return DispatchD3DXLoadSurfaceFromSurface(Slot, dst, dstPal, dstR, src, srcPal, srcR, filter, colorKey);
}

template <size_t Slot>
HRESULT WINAPI hkD3DXFilterTexture(IDirect3DBaseTexture9 *tex, const PALETTEENTRY *pal, UINT srcLevel, DWORD filter)
{
	return DispatchD3DXFilterTexture(Slot, tex, pal, srcLevel, filter);
}

void *const kD3dxSurfThunks[kMaxD3dxSurfSlots] = {
	reinterpret_cast<void *>(&hkD3DXLoadSurfaceFromSurface<0>), reinterpret_cast<void *>(&hkD3DXLoadSurfaceFromSurface<1>),
	reinterpret_cast<void *>(&hkD3DXLoadSurfaceFromSurface<2>), reinterpret_cast<void *>(&hkD3DXLoadSurfaceFromSurface<3>),
	reinterpret_cast<void *>(&hkD3DXLoadSurfaceFromSurface<4>), reinterpret_cast<void *>(&hkD3DXLoadSurfaceFromSurface<5>),
	reinterpret_cast<void *>(&hkD3DXLoadSurfaceFromSurface<6>), reinterpret_cast<void *>(&hkD3DXLoadSurfaceFromSurface<7>),
};

void *const kD3dxFilterThunks[kMaxD3dxSurfSlots] = {
	reinterpret_cast<void *>(&hkD3DXFilterTexture<0>), reinterpret_cast<void *>(&hkD3DXFilterTexture<1>),
	reinterpret_cast<void *>(&hkD3DXFilterTexture<2>), reinterpret_cast<void *>(&hkD3DXFilterTexture<3>),
	reinterpret_cast<void *>(&hkD3DXFilterTexture<4>), reinterpret_cast<void *>(&hkD3DXFilterTexture<5>),
	reinterpret_cast<void *>(&hkD3DXFilterTexture<6>), reinterpret_cast<void *>(&hkD3DXFilterTexture<7>),
};

void EnqueueD3DX9Module(HMODULE hm)
{
	if (!hm)
		return;
	const uint32_t tail = g_d3dxQueueTail.load(std::memory_order_acquire);
	const uint32_t count = tail < kD3dxQueueCap ? tail : kD3dxQueueCap;
	for (uint32_t i = 0; i < count; ++i) {
		if (g_d3dxQueue[i] == hm)
			return;
	}
	const uint32_t idx = g_d3dxQueueTail.fetch_add(1, std::memory_order_acq_rel);
	if (idx < kD3dxQueueCap)
		g_d3dxQueue[idx] = hm;
}

void FlushPendingD3DX9Hooks()
{
	static const char *const kD3dxList[] = {
		"d3dx9_25.dll", "d3dx9_36.dll", "d3dx9_40.dll", "d3dx9_42.dll", "d3dx9_43.dll"
	};
	for (const char *dll : kD3dxList) {
		if (HMODULE h = GetModuleHandleA(dll))
			EnqueueD3DX9Module(h);
	}
	const uint32_t tail = g_d3dxQueueTail.load(std::memory_order_acquire);
	const uint32_t limit = tail < kD3dxQueueCap ? tail : kD3dxQueueCap;
	while (g_d3dxQueueHead < limit) {
		HMODULE hm = g_d3dxQueue[g_d3dxQueueHead++];
		if (hm)
			OnD3DX9ModuleLoaded(hm);
	}
}

bool IsD3D9PathA(LPCSTR path)
{
	if (!path || !path[0]) return false;
	const char *base = path;
	for (const char *p = path; *p; ++p) {
		if (*p == '\\' || *p == '/') base = p + 1;
	}
	return _stricmp(base, "d3d9.dll") == 0 || _stricmp(base, "d3d9") == 0;
}

bool IsD3D9BaseNameW(HMODULE mod)
{
	if (!mod) return false;
	wchar_t path[MAX_PATH] = {};
	const DWORD len = GetModuleFileNameW(mod, path, MAX_PATH);
	if (!len || len >= MAX_PATH) return false;
	const wchar_t *base = path;
	for (const wchar_t *p = path; *p; ++p) {
		if (*p == L'\\' || *p == L'/') base = p + 1;
	}
	return _wcsicmp(base, L"d3d9.dll") == 0;
}

void TryHookD3D9(HMODULE mod, bool allowLog)
{
	if (g_d3d9Hooked.load(std::memory_order_acquire) || g_d3d9Incompatible.load(std::memory_order_acquire) || !mod)
		return;

	wchar_t path[MAX_PATH] = {};
	const DWORD len = GetModuleFileNameW(mod, path, MAX_PATH);
	if (!len || len >= MAX_PATH)
		return;
	const wchar_t *base = wcsrchr(path, L'\\');
	if (!base || _wcsicmp(base + 1, L"d3d9.dll") != 0)
		return;
	if (!IsSystemModulePath(mod)) {
		// Never mark g_d3d9Incompatible on non-system d3d9.dll: keep the bridge armed so the game's
		// LoadLibraryA("d3d9.dll") / GetProcAddress redirects cleanly to system32/SysWOW64 d3d9.dll.
		if (allowLog && !g_loggedNonSysSkip.exchange(true, std::memory_order_acq_rel))
			LogInfo("D3D9Bridge: ignoring non-system d3d9.dll (routing game to system d3d9.dll)");
		return;
	}
	if (InterlockedCompareExchange(&g_d3d9HookStarted, 1, 0) != 0) {
		if (allowLog) {
			for (int i = 0; i < 500 && !g_d3d9Hooked.load(std::memory_order_acquire) &&
			                !g_d3d9Incompatible.load(std::memory_order_acquire); ++i) {
				Sleep(1);
			}
		}
		return;
	}

	HMODULE pinned = nullptr;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, path, &pinned) || pinned != mod) {
		g_d3d9Incompatible.store(true, std::memory_order_release);
		if (allowLog) LogWarn("D3D9Bridge: failed to pin system d3d9.dll -> staying passive");
		return;
	}
	void *fn = ResolveExportRaw(pinned, "Direct3DCreate9"), *fnEx = ResolveExportRaw(pinned, "Direct3DCreate9Ex");
	if (!fn) {
		g_d3d9Incompatible.store(true, std::memory_order_release);
		if (allowLog) LogError("D3D9Bridge: failed to resolve Direct3DCreate9");
		return;
	}
	g_fnDirect3DCreate9Ex = reinterpret_cast<Direct3DCreate9ExFn>(fnEx);
	g_pinnedD3D9.store(pinned, std::memory_order_release);
	if (PatchInlineJump5(fn, reinterpret_cast<void *>(&hkDirect3DCreate9), reinterpret_cast<void **>(&g_origDirect3DCreate9))) {
		g_d3d9Hooked.store(true, std::memory_order_release);
		if (allowLog) LogInfo("D3D9Bridge: pinned system d3d9.dll; Direct3DCreate9 hotpatched");
	} else {
		g_origDirect3DCreate9 = reinterpret_cast<Direct3DCreate9Fn>(fn);
		g_d3d9Hooked.store(true, std::memory_order_release);
		if (allowLog) LogInfo("D3D9Bridge: pinned system d3d9.dll; using IAT GetProcAddress fallback");
	}
}

HMODULE LoadSystemD3D9(LoadLibraryAFn loaderFn)
{
	char sysDir[MAX_PATH] = {}, sysD3d9[MAX_PATH] = {};
	if (GetSystemDirectoryA(sysDir, MAX_PATH) == 0) return nullptr;
	_snprintf_s(sysD3d9, sizeof(sysD3d9), _TRUNCATE, "%s\\d3d9.dll", sysDir);
	return loaderFn ? loaderFn(sysD3d9) : LoadLibraryA(sysD3d9);
}

DWORD WINAPI PreloadSystemD3D9Proc(LPVOID)
{
	if (!g_d3d9Hooked.load(std::memory_order_acquire) && !g_d3d9Incompatible.load(std::memory_order_acquire)) {
		HMODULE hmSys = FindLoadedSystemModule(L"d3d9.dll");
		const bool preloaded = (hmSys == nullptr);
		if (!hmSys) hmSys = LoadSystemD3D9(nullptr);
		if (hmSys) {
			if (preloaded) LogInfo("D3D9Bridge: preloaded system d3d9.dll (bypassed local proxy)");
			TryHookD3D9(hmSys, true);
		}
	}
	return 0;
}

HMODULE WINAPI hkIatLoadLibraryA(LPCSTR path)
{
	if (path && !g_d3d9Incompatible.load(std::memory_order_acquire) && IsD3D9PathA(path)) {
		if (HMODULE hmSys = LoadSystemD3D9(g_origIatLoadLibraryA)) {
			if (!g_loggedRedirect.exchange(true, std::memory_order_acq_rel))
				LogInfo("D3D9Bridge: redirected LoadLibraryA(\"%s\") -> system d3d9.dll", path);
			TryHookD3D9(hmSys, true);
			return hmSys;
		}
	}
	HMODULE hm = g_origIatLoadLibraryA ? g_origIatLoadLibraryA(path) : nullptr;
	if (hm && path && !g_d3d9Hooked.load(std::memory_order_acquire) &&
	    !g_d3d9Incompatible.load(std::memory_order_acquire) && IsD3D9PathA(path)) {
		TryHookD3D9(hm, true);
	}
	return hm;
}

FARPROC WINAPI hkIatGetProcAddress(HMODULE mod, LPCSTR proc)
{
	if (!g_d3d9Incompatible.load(std::memory_order_acquire) && proc &&
	    (reinterpret_cast<uintptr_t>(proc) >> 16) != 0 && strcmp(proc, "Direct3DCreate9") == 0) {
		if (IsSystemModulePath(mod)) {
			TryHookD3D9(mod, true);
		} else if (IsD3D9BaseNameW(mod)) {
			HMODULE hmSys = g_pinnedD3D9.load(std::memory_order_acquire);
			if (!hmSys) hmSys = FindLoadedSystemModule(L"d3d9.dll");
			if (!hmSys) hmSys = LoadSystemD3D9(nullptr);
			if (hmSys) TryHookD3D9(hmSys, true);
		}
		if (g_d3d9Hooked.load(std::memory_order_acquire) && !g_d3d9Incompatible.load(std::memory_order_acquire) &&
		    (mod == g_pinnedD3D9.load(std::memory_order_acquire) || IsD3D9BaseNameW(mod))) {
			return reinterpret_cast<FARPROC>(&hkDirect3DCreate9);
		}
	}
	return g_origIatGetProcAddr ? g_origIatGetProcAddr(mod, proc) : nullptr;
}

bool UnicodeEqualsNoCase(const LdrUnicodeString *u, const wchar_t *lit)
{
	if (!u || !u->Buffer || !lit) return false;
	const size_t n = u->Length / sizeof(wchar_t);
	return wcslen(lit) == n && _wcsnicmp(u->Buffer, lit, n) == 0;
}

bool UnicodeStartsWithNoCase(const LdrUnicodeString *u, const wchar_t *prefix)
{
	if (!u || !u->Buffer || !prefix) return false;
	const size_t n = u->Length / sizeof(wchar_t), p = wcslen(prefix);
	return n >= p && _wcsnicmp(u->Buffer, prefix, p) == 0;
}

static constexpr const wchar_t *kCaptureDllsW[] = {
	L"graphics-hook32.dll", L"DiscordHook.dll", L"RTSSHooks.dll", L"GameOverlayRenderer.dll",
	L"OWClient.dll", L"medal-hook32.dll", L"bdcam.dll", L"bdcam32.dll", L"action_x86.dll", L"fraps32.dll", L"dxtorycore.dll"
};
std::atomic<bool> g_hasCaptureDll{ false };

// Runs under Windows Loader Lock: never allocate heap, do file I/O, or load DLLs here.
VOID CALLBACK OnLdrDllNotification(ULONG reason, const LdrDllNotificationData *data, PVOID)
{
	if (reason != kLdrDllNotificationLoaded || !data || !data->Loaded.DllBase)
		return;
	auto hm = reinterpret_cast<HMODULE>(data->Loaded.DllBase);
	if (UnicodeStartsWithNoCase(data->Loaded.BaseDllName, L"d3dx9_")) {
		EnqueueD3DX9Module(hm);
	} else if (!g_d3d9Hooked.load(std::memory_order_acquire) && !g_d3d9Incompatible.load(std::memory_order_acquire) &&
	           UnicodeEqualsNoCase(data->Loaded.BaseDllName, L"d3d9.dll")) {
		TryHookD3D9(hm, false);
	} else {
		for (const wchar_t *name : kCaptureDllsW) {
			if (UnicodeEqualsNoCase(data->Loaded.BaseDllName, name)) {
				g_hasCaptureDll.store(true, std::memory_order_release);
				break;
			}
		}
	}
}

} // namespace

void OnD3DX9ModuleLoaded(HMODULE hD3DX)
{
	if (!hD3DX) return;
	if (g_cfg.d3dxGpuCopy) {
		bool seen = false;
		for (size_t i = 0; i < g_hookedSurfCount; ++i)
			if (g_hookedSurfMods[i] == hD3DX) { seen = true; break; }
		if (!seen && g_hookedSurfCount < kMaxD3dxSurfSlots) {
			const size_t slot = g_hookedSurfCount++;
			g_hookedSurfMods[slot] = hD3DX;
			if (PatchExportJump5(hD3DX, "D3DXLoadSurfaceFromSurface", kD3dxSurfThunks[slot], reinterpret_cast<void **>(&g_origD3DXLoadSurf[slot])))
				LogInfo("Hooked D3DXLoadSurfaceFromSurface -> GPU StretchRect (slot=%zu mod=%p)", slot, static_cast<void *>(hD3DX));
			if (PatchExportJump5(hD3DX, "D3DXFilterTexture", kD3dxFilterThunks[slot], reinterpret_cast<void **>(&g_origD3DXFilterTex[slot])))
				LogInfo("Hooked D3DXFilterTexture -> GPU GenerateMips (slot=%zu mod=%p)", slot, static_cast<void *>(hD3DX));
		}
	}
	if (g_cfg.fontAtlas || g_cfg.worldTextGpu) HookD3DX9FontExports(hD3DX);
}

void DestroyReleasedDevice(ProxyD3D11Device9 *dev)
{
	AcquireSRWLockExclusive(&g_mainLock);
	const bool primary = g_mainDevice.load(std::memory_order_relaxed) == dev;
	if (primary) g_mainDevice.store(nullptr, std::memory_order_release);
	ReleaseSRWLockExclusive(&g_mainLock);
	if (primary) UnhookGameWindow();
	delete dev;
	if (primary) g_mainSlotBusy.store(false, std::memory_order_release);
}

void SetDeviceReadyCallback(DeviceReadyFn fn, NativeReadyFn native, NativeReadyFn rebind)
{
	g_onDeviceReady = fn;
	g_onNativeReady = native;
	g_rebindNativeWindow = rebind;
}
void SetWndProcFilter(WndProcFilterFn fn) { g_wndProcFilter = fn; }

bool InstallD3D9Bridge()
{
	// Use exe-local IAT hooks for d3d9.dll + official ntdll!LdrRegisterDllNotification for late loads.
	HMODULE exe = GetModuleHandleA(nullptr);
	PatchIat(exe, "kernel32.dll", "LoadLibraryA", reinterpret_cast<void *>(&hkIatLoadLibraryA), reinterpret_cast<void **>(&g_origIatLoadLibraryA));
	PatchIat(exe, "kernel32.dll", "GetProcAddress", reinterpret_cast<void *>(&hkIatGetProcAddress), reinterpret_cast<void **>(&g_origIatGetProcAddr));
	if (HMODULE ntdll = GetModuleHandleA("ntdll.dll")) {
		if (auto regFn = reinterpret_cast<LdrRegisterDllNotificationFn>(GetProcAddress(ntdll, "LdrRegisterDllNotification")))
			regFn(0, &OnLdrDllNotification, nullptr, &g_ldrNotifyCookie);
	}
	for (const wchar_t *name : kCaptureDllsW) {
		if (GetModuleHandleW(name)) { g_hasCaptureDll.store(true, std::memory_order_release); break; }
	}
	if (HMODULE existingSys = FindLoadedSystemModule(L"d3d9.dll")) {
		TryHookD3D9(existingSys, true);
	} else if (HasLocalD3D9Dll() || GetModuleHandleA("d3d9.dll") != nullptr) {
		HANDLE th = CreateThread(nullptr, 0, &PreloadSystemD3D9Proc, nullptr, 0, nullptr);
		if (th) CloseHandle(th);
	}
	LogInfo("D3D9Bridge armed (iat=%d/%d ldr=%d d3d9=%d)",
	        g_origIatLoadLibraryA ? 1 : 0, g_origIatGetProcAddr ? 1 : 0,
	        g_ldrNotifyCookie ? 1 : 0, g_d3d9Hooked.load(std::memory_order_acquire) ? 1 : 0);
	return !g_d3d9Incompatible.load(std::memory_order_acquire);
}

void ShutdownD3D9Bridge()
{
	if (g_ldrNotifyCookie) {
		if (HMODULE ntdll = GetModuleHandleA("ntdll.dll")) {
			if (auto unregFn = reinterpret_cast<LdrUnregisterDllNotificationFn>(GetProcAddress(ntdll, "LdrUnregisterDllNotification")))
				unregFn(g_ldrNotifyCookie);
		}
		g_ldrNotifyCookie = nullptr;
	}
	g_mainDevice.store(nullptr, std::memory_order_release);
	UnhookGameWindow();
}

bool IsExternalCaptureD3D9Detour(void *fn)
{
	if (!fn || !g_hasCaptureDll.load(std::memory_order_acquire)) return false;
	HMODULE capMods[sizeof(kCaptureDllsW) / sizeof(kCaptureDllsW[0])]{};
	size_t nCap = 0;
	for (const wchar_t *name : kCaptureDllsW) {
		if (HMODULE hm = GetModuleHandleW(name)) capMods[nCap++] = hm;
	}
	if (nCap == 0) return false;
	uintptr_t cur = reinterpret_cast<uintptr_t>(fn);
	for (int hop = 0; hop < 6 && cur; ++hop) {
		HMODULE hm = nullptr;
		if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		                       reinterpret_cast<LPCSTR>(cur), &hm) && hm) {
			for (size_t i = 0; i < nCap; ++i) {
				if (hm == capMods[i]) {
					static HMODULE s_loggedMod = nullptr;
					if (s_loggedMod != hm) {
						s_loggedMod = hm;
						char modName[128]{};
						GetModuleFileNameA(hm, modName, sizeof(modName));
						const char *base = strrchr(modName, '\\');
						LogInfo("D3D9Bridge: capture/overlay hook '%s' detected on D3D9 detour -> routing to native D3D11/DXGI capture", base ? (base + 1) : modName);
					}
					return true;
				}
			}
		}
		if (!IsReadableRange(reinterpret_cast<const void *>(cur), 6)) break;
		const auto *p = reinterpret_cast<const uint8_t *>(cur);
		if (p[0] == 0xEB) cur = static_cast<uintptr_t>(static_cast<intptr_t>(cur + 2) + static_cast<int8_t>(p[1]));
		else if (p[0] == 0xE9) { int32_t rel = 0; memcpy(&rel, p + 1, 4); cur = static_cast<uintptr_t>(static_cast<intptr_t>(cur + 5) + rel); }
		else if (p[0] == 0xFF && p[1] == 0x25) { uintptr_t ptr = 0; memcpy(&ptr, p + 2, 4); if (!IsReadableRange(reinterpret_cast<const void *>(ptr), 4)) break; memcpy(&cur, reinterpret_cast<const void *>(ptr), 4); }
		else if (p[0] == 0x68 && p[5] == 0xC3) memcpy(&cur, p + 1, 4);
		else break;
	}
	return false;
}

bool InvokeD3D9ResetDetourSafe(void *detourFn, void *dev, void *pPP, HRESULT &outHr)
{
	uintptr_t badAddr = 0;
	if (!ValidateJumpChainExecutable(detourFn, &badAddr)) {
		LogWarn("D3D9Bridge: broken external Reset detour chain (bad=0x%08X) -> falling back to ResetInternal", static_cast<unsigned>(badAddr));
		return false;
	}
	DWORD excCode = 0; uintptr_t excEip = 0;
	__try {
		outHr = reinterpret_cast<HRESULT(STDMETHODCALLTYPE *)(void *, void *)>(detourFn)(dev, pPP); return true;
	} __except (excCode = GetExceptionCode(), excEip = reinterpret_cast<uintptr_t>(GetExceptionInformation()->ExceptionRecord->ExceptionAddress), EXCEPTION_EXECUTE_HANDLER) {
		LogWarn("D3D9Bridge: exception in Reset chain (code=0x%08X eip=0x%08X)", static_cast<unsigned>(excCode), static_cast<unsigned>(excEip));
		return false;
	}
}

bool InvokeD3D9EndSceneDetourSafe(void *detourFn, void *dev, HRESULT &outHr)
{
	DWORD excCode = 0; uintptr_t excEip = 0;
	__try {
		outHr = reinterpret_cast<HRESULT(STDMETHODCALLTYPE *)(void *)>(detourFn)(dev); return true;
	} __except (excCode = GetExceptionCode(), excEip = reinterpret_cast<uintptr_t>(GetExceptionInformation()->ExceptionRecord->ExceptionAddress), EXCEPTION_EXECUTE_HANDLER) {
		LogWarn("D3D9Bridge: external EndScene hook faulted (code=0x%08X eip=0x%08X) -> disabling detour", static_cast<unsigned>(excCode), static_cast<unsigned>(excEip));
		return false;
	}
}

bool InvokeD3D9PresentDetourSafe(void *detourFn, void *dev, const void *pSrc, const void *pDst, HWND hWnd, const void *pDirty, HRESULT &outHr)
{
	DWORD excCode = 0; uintptr_t excEip = 0;
	__try {
		outHr = reinterpret_cast<HRESULT(STDMETHODCALLTYPE *)(void *, const void *, const void *, HWND, const void *)>(detourFn)(dev, pSrc, pDst, hWnd, pDirty); return true;
	} __except (excCode = GetExceptionCode(), excEip = reinterpret_cast<uintptr_t>(GetExceptionInformation()->ExceptionRecord->ExceptionAddress), EXCEPTION_EXECUTE_HANDLER) {
		LogWarn("D3D9Bridge: external Present hook faulted (code=0x%08X eip=0x%08X) -> disabling detour", static_cast<unsigned>(excCode), static_cast<unsigned>(excEip));
		return false;
	}
}

} // namespace mc::gfx
