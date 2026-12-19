// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#pragma once

#include <windows.h>

namespace mc::gfx {

class ProxyD3D11Device9;
using DeviceReadyFn   = void (*)(ProxyD3D11Device9 *dev);
using NativeReadyFn   = void (*)(HWND hwnd);
using WndProcFilterFn = bool (*)(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

void DestroyReleasedDevice(ProxyD3D11Device9 *dev);
void SetDeviceReadyCallback(DeviceReadyFn fn, NativeReadyFn native, NativeReadyFn rebind);
void SetWndProcFilter(WndProcFilterFn fn);
bool InstallD3D9Bridge();
void ShutdownD3D9Bridge();

// Called when a d3dx9_*.dll module is loaded (by bridge watcher or at startup).
void OnD3DX9ModuleLoaded(HMODULE hD3DX);

// True if a dual-API DXGI/D3D9 capture or overlay hook (OBS, Discord, Steam, RTSS, etc.) has detoured `fn`;
// skipping its D3D9 detour lets it capture ModernCore cleanly via our native D3D11/DXGI swapchain.
bool IsExternalCaptureD3D9Detour(void *fn);
bool InvokeD3D9ResetDetourSafe(void *detourFn, void *dev, void *pPP, HRESULT &outHr);
bool InvokeD3D9EndSceneDetourSafe(void *detourFn, void *dev, HRESULT &outHr);
bool InvokeD3D9PresentDetourSafe(void *detourFn, void *dev, const void *pSrc, const void *pDst,
                                 HWND hWnd, const void *pDirty, HRESULT &outHr);

} // namespace mc::gfx
