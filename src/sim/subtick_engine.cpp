// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#include "subtick_engine.h"
#include "subtick_policy.h"
#include "subtick_scroll.h"
#include "decoupled_loop.h"
#include "cpu_opt_gta.h"
#include "../core/sentinel.h"
#include "world_priority_budget.h"
#include "../core/config.h"
#include "../core/debug_session.h"
#include "../core/gta_addrs.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/rw_types.h"
#include "../core/samp_detect.h"
#include "../input/camera_1000hz.h"
#include "../input/raw_input_thread.h"
#include "../retained/local_live_pose.h"

#include <algorithm>
#include <intrin.h>
#include <mmsystem.h>
#include <stdint.h>
#include <string.h>
#include <windows.h>

namespace mc::sim {
namespace {

// GTA:SA 1.0 US addresses
constexpr uintptr_t kIdleCallSite             = 0x0053ECBDu;
constexpr uintptr_t kGameProcessFn            = 0x0053BEE0u;
constexpr uintptr_t kTimerUpdateFn            = 0x00561B10u;
constexpr uintptr_t kSampMouseLockSite        = 0x0053F417u;
constexpr uintptr_t kSampKeyLockSite          = 0x00541DF5u;
constexpr uintptr_t kAudioEngineObj           = 0x00B6BC90u;
constexpr uintptr_t kAudioEngineServiceFn     = 0x00507750u;
constexpr uintptr_t kTheCameraObj             = 0x00B6F028u;
constexpr uintptr_t kCamGetFadeStatusFn       = 0x0050AE20u;
constexpr uintptr_t kMenuActiveAddr           = 0x00BA67A4u;
constexpr uintptr_t kGameStateAddr            = 0x00C8D4C0u;
constexpr uintptr_t kHwndAddr                 = 0x00C97C1Cu;
constexpr uintptr_t kPlayerInFocusAddr        = 0x00B7CD74u;
constexpr uintptr_t kPlayersArrayPedAddr      = 0x00B7CD98u;
constexpr uintptr_t kCodePauseAddr            = 0x00B7CB48u;
constexpr uintptr_t kUserPauseAddr            = 0x00B7CB49u;
constexpr uintptr_t kCutsceneProcAddr         = 0x00B5F852u;
constexpr uintptr_t kEnableReqListPurgeAddr   = 0x008E4CA4u;
constexpr uintptr_t kUpdateRwMatrix           = 0x00446F90u;
constexpr uintptr_t kUpdateRwFrame            = 0x00532B00u;
constexpr uintptr_t kUpdateRpHAnim            = 0x00532B20u;
constexpr uintptr_t kPedIkPitchForSlope       = 0x005FE0E0u;
constexpr uintptr_t kShoulderBoneRotation     = 0x005DF560u;
constexpr uintptr_t kPedIntelAfterPreRender   = 0x006019B0u;
constexpr uintptr_t kPedIntelGetTaskUseGun    = 0x00600F70u;
constexpr uintptr_t kPedIntelGetTaskSwim      = 0x00601070u;
constexpr uintptr_t kPedIntelGetTaskJetPack   = 0x00601110u;
constexpr uintptr_t kPedIntelGetTaskInAir     = 0x00601150u;
constexpr uintptr_t kTaskSwimApplyRollAndPitch = 0x0068A8E0u;
constexpr uintptr_t kPad0Addr                 = 0x00B73458u;
constexpr uintptr_t kTimerMsRatioAddr         = 0x00B7CB2Cu;
constexpr uintptr_t kTimerTimeScaleAddr       = 0x00B7CB64u;
constexpr uintptr_t kTimerTimeInMsPauseAddr   = 0x00B7CB7Cu;
constexpr uintptr_t kTimerTimeInMsNonClipAddr = 0x00B7CB80u;
constexpr uintptr_t kTimerTimeInMsAddr        = 0x00B7CB84u;
constexpr uintptr_t kTimerSkipProcessAddr     = 0x00B7CB89u;
constexpr uintptr_t kCallTimerUpdateVars      = 0x00561C58u;
constexpr uintptr_t kDuckProcessPedVtblSlot   = 0x00870BE0u;
constexpr uintptr_t kCallDuckedDuckJustDown   = 0x00687FFAu;
constexpr uintptr_t kCallDuckedGetSprint      = 0x00688009u;
constexpr uintptr_t kCallDuckedJumpJustDown   = 0x00688018u;
constexpr uintptr_t kCallUpdatePads           = 0x0053BEE6u;
constexpr uintptr_t kCallStreamingUpdate      = 0x0053BF0Bu;
constexpr uintptr_t kCallAudioZonesUpdate     = 0x0053BF7Du;
constexpr uintptr_t kCallSprite2dInitFrame    = 0x0053BFAEu;
constexpr uintptr_t kCallFontInitFrame        = 0x0053BFB3u;
constexpr uintptr_t kCallPathsStreamUpdate    = 0x0053BFD8u;
constexpr uintptr_t kCallSkidmarksUpdate      = 0x0053BFECu;
constexpr uintptr_t kCallPopUpdateA           = 0x0053C030u;
constexpr uintptr_t kCallPopUpdateB           = 0x0053C054u;
constexpr uintptr_t kCallGameProcessEvent     = 0x0053C077u;
constexpr uintptr_t kCallCloudsUpdate         = 0x0053C07Cu;
constexpr uintptr_t kCallMovingThingsUpdate   = 0x0053C081u;
constexpr uintptr_t kCallUserDisplayProcess   = 0x0053C08Bu;
constexpr uintptr_t kCallPostEffectsUpdate    = 0x0053C0D5u;
constexpr uintptr_t kCallTimeCycleUpdate      = 0x0053C0DAu;
constexpr uintptr_t kCallCoronasSunMoon       = 0x0053C136u;
constexpr uintptr_t kCallCoronasUpdate        = 0x0053C13Bu;
constexpr uintptr_t kCallPermShadowsUpdate    = 0x0053C140u;
constexpr uintptr_t kCallPlantMgrUpdate       = 0x0053C159u;
constexpr uintptr_t kCallCustBldRendUpdate    = 0x0053C15Eu;
constexpr uintptr_t kCallStencilShadowsProc   = 0x0053C1ABu;
constexpr uintptr_t kCallGenRandomCars        = 0x0053C1C1u;
constexpr uintptr_t kCallGenRoadBlocks        = 0x0053C1C6u;
constexpr uintptr_t kCallRemDistantCars       = 0x0053C1CBu;
constexpr uintptr_t kCallRemCarsPoolFull      = 0x0053C1D0u;
constexpr uintptr_t kCallFxUpdate             = 0x0053C1F0u;
constexpr uintptr_t kCallInteriorManUpdate    = 0x0053C20Bu;
constexpr uintptr_t kJmpPreRenderWater        = 0x0053C23Au;

constexpr int64_t kMinSafeSimUs      = 1015;
constexpr int64_t kRenderHeadroomUs  = 350;
// 32 ms minimum crouch dwell (matches ModernTick v1.0.5: ~64 ms total bIsDucking lifetime with blend-in/out).
constexpr int64_t kDuckMinDwellUs    = 32000;
constexpr int64_t kVanillaTaskStepUs = 16667;
constexpr DWORD   kHiResTimerFlag    = 0x00000002u;

using IdleFn = void(__cdecl *)(void *); using VoidFn = void(__cdecl *)();
using TimerUpdateVarsFn = void(__cdecl *)(float); using VecBoolFn = uint8_t(__cdecl *)(const void *);
using TaskProcessPedFn = uint8_t(__thiscall *)(void *, void *); using PadBoolFn = uint8_t(__thiscall *)(void *);
using GetTaskUseGunFn = void *(__thiscall *)(void *); using CamGetFadeStatusFn = int(__thiscall *)(void *);
using BoolArgFn = void(__cdecl *)(uint8_t); using AudioZonesFn = void(__cdecl *)(uint32_t, float, float, float);
using PathsStreamFn = void(__thiscall *)(void *, uint8_t); using FxUpdateFn = void(__thiscall *)(void *, void *, float);
using ThisVoidFn = void(__thiscall *)(void *);
using NtSetTimerResFn = LONG(NTAPI *)(ULONG, BOOLEAN, PULONG);
using CreateWaitTimerExFn = HANDLE(WINAPI *)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);

struct Rel32Guard { uintptr_t site; uint8_t opcode; void *hookFn; uintptr_t origTarget; bool installed; };

int64_t         g_qpcFreq = 10000000LL;
HANDLE          g_waitTimer = nullptr;
bool            g_highResTimer = false, g_timerBoosted = false, g_ntTimerBoosted = false;
NtSetTimerResFn g_ntSetTimerRes = nullptr;
ULONG           g_actualTimerRes100ns = 10000;
bool            g_nativeD3D9 = false; // [SimThread]
float           g_nativeFullHz = 0.0f;
uint32_t        g_nativeSubticks = 0;
bool            g_installed = false, g_idleHookInstalled = false, g_gpEventInstalled = false, g_duckVtblInstalled = false;
uintptr_t       g_duckOrigTarget = 0;

constexpr int   kMaxChain = 6;
IdleFn          g_idleChain[kMaxChain]{};
VoidFn          g_gpEventChain[kMaxChain]{};
int             g_idleChainLen = 0, g_gpEventChainLen = 0, g_idleRechainCount = 0, g_gpEventRechainCount = 0;
int             g_inHookedIdle = 0, g_inGpEventGuard = 0, g_bypassedIdleFrames = 0;

volatile LONG g_subtickActive = 0, g_subtickExiting = 0, g_subtickDownsample = 0, g_subtickClampDuck = 0, g_inSimOnlyTick = 0;
uint32_t g_lastActiveMode = 0, g_lastTargetSimHz = 0, g_lastRenderSubmitHz = 0;
int64_t g_nextSimQpc = 0, g_nextRenderQpc = 0, g_lastTickQpc = 0, g_lastTimerUpdateQpc = 0, g_subtickPaceSleepQpc = 0;
int64_t g_lastVehSyncQpc = 0, g_lastFullIdleDurQpc = 0, g_emaSubDurQpc = 0, g_streamGraceUntilQpc = 0, g_lastPedPosQpc = 0, g_lastAudioServiceQpc = 0;
bool g_cpuBoundPed = false, g_slowIdleLatch = false, g_hasLastPedPos = false;
float g_lastPedPos[3] = {}; int32_t g_lastCurrArea = -1;
uint8_t g_slowIdleStreak = 0u, g_fastIdleStreak = 0u, g_heavySubProbe = 0u;
int g_simTicksSinceRender = 0;
float g_fxAccumDt = 0.0f;
double g_timerFracMs = 0.0, g_timerNonClipFracMs = 0.0, g_timerPauseFracMs = 0.0;
uint32_t g_lastPauseMs = 0;
bool g_hasLastPauseMs = false;

struct PlayerSyncSnapshot {
	bool    valid = false, isDucking = false, hasUseGunAnim = false;
	uint8_t combatKeys = 0;
	int16_t stickX = 0, stickY = 0;
	int8_t  activeSlot = -1;
	int32_t activeAmmo = 0;
};

int64_t            g_duckDwellUntilQpc = 0, g_duckCdLastQpc = 0;
bool               g_duckPendingDuck = false, g_duckPendingSprint = false, g_duckPendingJump = false;
PlayerSyncSnapshot g_lastSyncedSnap = {};

int64_t QpcNow() { LARGE_INTEGER li{}; QueryPerformanceCounter(&li); return li.QuadPart; }

void PacerWaitUntil(int64_t targetQpc)
{
	const int64_t now = QpcNow();
	if (now >= targetQpc) return;
	g_simInPaceSleep.store(true, std::memory_order_relaxed);
	const bool fineWake = g_highResTimer && (g_actualTimerRes100ns <= 6000u);
	const int64_t spinGuard = (g_qpcFreq * (fineWake ? 600LL : 1400LL)) / 1000000LL;
	const int64_t minSleep  = (g_qpcFreq * (fineWake ? 1000LL : 2000LL)) / 1000000LL;
	const int64_t rem = targetQpc - now;
	if (g_waitTimer && rem > minSleep) {
		const int64_t sleepTicks = rem - spinGuard;
		const int64_t sleep100ns = (g_qpcFreq == 10000000LL)
			? sleepTicks
			: ((sleepTicks / g_qpcFreq) * 10000000LL + ((sleepTicks % g_qpcFreq) * 10000000LL) / g_qpcFreq);
		if (sleep100ns >= 1000LL) {
			LARGE_INTEGER due{};
			due.QuadPart = -sleep100ns;
			if (SetWaitableTimer(g_waitTimer, &due, 0, nullptr, nullptr, FALSE)) {
				for (;;) {
					const int64_t leftQpc = targetQpc - QpcNow();
					if (leftQpc <= spinGuard) break;
					const DWORD remMs = static_cast<DWORD>((leftQpc * 1000LL) / g_qpcFreq) + 10u;
					if (MsgWaitForMultipleObjects(1, &g_waitTimer, FALSE, remMs, QS_SENDMESSAGE) != WAIT_OBJECT_0 + 1)
						break;
					MSG msg{};
					PeekMessageA(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
				}
			}
		}
	}
	while (QpcNow() < targetQpc)
		_mm_pause();
	const int64_t endQpc = QpcNow();
	if (endQpc > now) g_subtickPaceSleepQpc += (endQpc - now);
	g_simInPaceSleep.store(false, std::memory_order_relaxed);
}

inline uint8_t *GetLocalPlayerPed()
{
	const uint8_t idx = *reinterpret_cast<const uint8_t *>(kPlayerInFocusAddr);
	return (idx < 2u) ? *reinterpret_cast<uint8_t *const *>(kPlayersArrayPedAddr + static_cast<size_t>(idx) * 0x190u) : nullptr;
}

void ResetDuckLatch() { g_duckDwellUntilQpc = 0; g_duckPendingDuck = g_duckPendingSprint = g_duckPendingJump = false; }
void ResetTimerCarry() { g_timerFracMs = g_timerNonClipFracMs = g_timerPauseFracMs = 0.0; g_hasLastPauseMs = false; }

void ResetClocks()
{
	g_nextSimQpc = g_nextRenderQpc = g_lastTickQpc = g_lastFullIdleDurQpc = g_emaSubDurQpc = g_lastAudioServiceQpc = 0;
	g_simTicksSinceRender = 0; g_heavySubProbe = 0u;
	ResetTimerCarry(); ResetDuckLatch();
	g_duckCdLastQpc = 0; g_fxAccumDt = 0.0f; g_lastSyncedSnap.valid = false; SubtickScrollReset(); SubtickGpEventReset();
}

uintptr_t ReadRel32Target(uintptr_t site, uint8_t expectedOp)
{
	__try {
		const auto *p = reinterpret_cast<const uint8_t *>(site);
		if (p[0] != expectedOp) return 0;
		int32_t rel = 0;
		memcpy(&rel, p + 1, 4);
		return site + 5u + static_cast<uintptr_t>(static_cast<intptr_t>(rel));
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		return 0;
	}
}

template <size_t Idx> void __cdecl GuardVoid();
uint8_t __cdecl GuardPlantMgrUpdate(const void *pos);
uint8_t __cdecl GuardStencilShadowsProc(const void *pos);
void __cdecl HookedTimerUpdateVariables(float timeElapsed);
uint8_t __fastcall HookedDuckedDuckJustDown(void *pad, void *);
uint8_t __fastcall HookedDuckedGetSprint(void *pad, void *);
uint8_t __fastcall HookedDuckedJumpJustDown(void *pad, void *);
void __cdecl GuardAudioZones(uint32_t force, float x, float y, float z);
void __fastcall GuardPathsStream(void *self, void *, uint8_t force);
template <size_t Idx> void __cdecl GuardBoolArg(uint8_t flag);
void __fastcall GuardFxUpdate(void *self, void *, void *rwCam, float dt);
void __fastcall GuardInteriorMan(void *self, void *);
void __cdecl GuardPreRenderWater();
void __cdecl GuardGameProcessEvent();
void __cdecl HookedUpdatePads();
bool InstallIdleHook();
bool InstallGpEventGuard();

Rel32Guard g_guards[] = {
	{ kCallSkidmarksUpdate,    0xE8, reinterpret_cast<void *>(&GuardVoid<0>),               0, false },
	{ kCallCoronasSunMoon,     0xE8, reinterpret_cast<void *>(&GuardVoid<1>),               0, false },
	{ kCallCoronasUpdate,      0xE8, reinterpret_cast<void *>(&GuardVoid<2>),               0, false },
	{ kCallPlantMgrUpdate,     0xE8, reinterpret_cast<void *>(&GuardPlantMgrUpdate),        0, false },
	{ kCallStencilShadowsProc, 0xE8, reinterpret_cast<void *>(&GuardStencilShadowsProc),    0, false },
	{ kJmpPreRenderWater,      0xE9, reinterpret_cast<void *>(&GuardPreRenderWater),        0, false },
	{ kCallTimerUpdateVars,    0xE8, reinterpret_cast<void *>(&HookedTimerUpdateVariables), 0, false },
	{ kCallDuckedDuckJustDown, 0xE8, reinterpret_cast<void *>(&HookedDuckedDuckJustDown),   0, false },
	{ kCallDuckedGetSprint,    0xE8, reinterpret_cast<void *>(&HookedDuckedGetSprint),      0, false },
	{ kCallDuckedJumpJustDown, 0xE8, reinterpret_cast<void *>(&HookedDuckedJumpJustDown),   0, false },
	{ kCallSprite2dInitFrame,  0xE8, reinterpret_cast<void *>(&GuardVoid<10>),              0, false },
	{ kCallFontInitFrame,      0xE8, reinterpret_cast<void *>(&GuardVoid<11>),              0, false },
	// Heavyweight non-local-player CGame::Process subsystems skipped on g_inSimOnlyTick:
	{ kCallStreamingUpdate,    0xE8, reinterpret_cast<void *>(&GuardVoid<12>),              0, false },
	{ kCallAudioZonesUpdate,   0xE8, reinterpret_cast<void *>(&GuardAudioZones),            0, false },
	{ kCallPathsStreamUpdate,  0xE8, reinterpret_cast<void *>(&GuardPathsStream),           0, false },
	{ kCallPopUpdateA,         0xE8, reinterpret_cast<void *>(&GuardBoolArg<15>),           0, false },
	{ kCallPopUpdateB,         0xE8, reinterpret_cast<void *>(&GuardBoolArg<16>),           0, false },
	{ kCallCloudsUpdate,       0xE8, reinterpret_cast<void *>(&GuardVoid<17>),              0, false },
	{ kCallMovingThingsUpdate, 0xE8, reinterpret_cast<void *>(&GuardVoid<18>),              0, false },
	{ kCallUserDisplayProcess, 0xE8, reinterpret_cast<void *>(&GuardVoid<19>),              0, false },
	{ kCallPostEffectsUpdate,  0xE8, reinterpret_cast<void *>(&GuardVoid<20>),              0, false },
	{ kCallTimeCycleUpdate,    0xE8, reinterpret_cast<void *>(&GuardVoid<21>),              0, false },
	{ kCallPermShadowsUpdate,  0xE8, reinterpret_cast<void *>(&GuardVoid<22>),              0, false },
	{ kCallCustBldRendUpdate,  0xE8, reinterpret_cast<void *>(&GuardVoid<23>),              0, false },
	{ kCallGenRandomCars,      0xE8, reinterpret_cast<void *>(&GuardVoid<24>),              0, false },
	{ kCallGenRoadBlocks,      0xE8, reinterpret_cast<void *>(&GuardVoid<25>),              0, false },
	{ kCallRemDistantCars,     0xE8, reinterpret_cast<void *>(&GuardVoid<26>),              0, false },
	{ kCallRemCarsPoolFull,    0xE8, reinterpret_cast<void *>(&GuardVoid<27>),              0, false },
	{ kCallFxUpdate,           0xE8, reinterpret_cast<void *>(&GuardFxUpdate),              0, false },
	{ kCallInteriorManUpdate,  0xE8, reinterpret_cast<void *>(&GuardInteriorMan),           0, false },
	{ kCallUpdatePads,         0xE8, reinterpret_cast<void *>(&HookedUpdatePads),           0, false },
};

template <size_t Idx> void __cdecl GuardVoid() { if (g_inSimOnlyTick) return; if (auto f = reinterpret_cast<VoidFn>(g_guards[Idx].origTarget)) f(); }
uint8_t *GetLocalOrContactVeh(uint8_t *p);
bool HasLocalPedSwimTask();
void SyncLocalRootsPreRender(bool hasVeh, bool syncPed, bool dirtyVehOnly);
void __cdecl GuardPreRenderWater()
{
	if (g_inSimOnlyTick) return;
	if (auto f = reinterpret_cast<VoidFn>(g_guards[5].origTarget)) f();
	// Publish camera, local/contact veh & ped root at the exact same (pubQpc, perQpc) before Scene3D; skip ped while swimming.
	if (!g_nativeD3D9 && g_subtickActive && !g_subtickExiting && !g_subtickDownsample && g_lastTargetSimHz > 0u && mc::retained::HasLocalLivePose()) {
		const int64_t per = (std::max)((g_qpcFreq * kMinSafeSimUs) / 1000000LL, g_qpcFreq / static_cast<int64_t>(g_lastTargetSimHz));
		const int64_t preT0 = QpcNow();
		const bool hasVeh = (GetLocalOrContactVeh(GetLocalPlayerPed()) != nullptr);
		const bool isSwim = HasLocalPedSwimTask();
		SyncLocalRootsPreRender(hasVeh, !isSwim, false);
		auto &cam = mc::input::Camera1000Hz::Instance();
		cam.PublishSubtickCamera(per, true);
		const int64_t camPub = cam.LastSubPublishQpc(), camPer = cam.LastSubPeriodQpc();
		const bool camAccepted = (camPub >= preT0 && camPer > 0), camSnap = cam.LastSubSnapped();
		mc::retained::SetLocalPreRenderRejected(!camAccepted);
		if (camAccepted) {
			if (hasVeh) mc::retained::PublishLocalVehPosePreRender(camPer, camPub, camSnap);
			if (!isSwim) mc::retained::PublishLocalPedRootPreRender(camPer, camPub, camSnap);
		}
		if (hasVeh) SyncLocalRootsPreRender(true, false, true); // re-dirty root so CAutomobile::PreRender doors/wheels sync
	}
}
template <size_t Idx> void __cdecl GuardBoolArg(uint8_t flag) { if (g_inSimOnlyTick) return; if (auto f = reinterpret_cast<BoolArgFn>(g_guards[Idx].origTarget)) f(flag); }
uint8_t __cdecl GuardPlantMgrUpdate(const void *p)     { if (g_inSimOnlyTick) return 1; auto f = reinterpret_cast<VecBoolFn>(g_guards[3].origTarget); return f ? f(p) : 1; }
uint8_t __cdecl GuardStencilShadowsProc(const void *p) { if (g_inSimOnlyTick) return 0; auto f = reinterpret_cast<VecBoolFn>(g_guards[4].origTarget); return f ? f(p) : 0; }
void __cdecl GuardAudioZones(uint32_t force, float x, float y, float z) { if (g_inSimOnlyTick) return; if (auto f = reinterpret_cast<AudioZonesFn>(g_guards[13].origTarget)) f(force, x, y, z); }
void __fastcall GuardPathsStream(void *self, void *, uint8_t force) { if (g_inSimOnlyTick) return; if (auto f = reinterpret_cast<PathsStreamFn>(g_guards[14].origTarget)) f(self, force); }
void __fastcall GuardInteriorMan(void *self, void *) { if (g_inSimOnlyTick) return; if (auto f = reinterpret_cast<ThisVoidFn>(g_guards[29].origTarget)) f(self); }
void __fastcall GuardFxUpdate(void *self, void *, void *rwCam, float dt)
{
	if (g_inSimOnlyTick) {
		g_fxAccumDt = (std::min)(0.1f, g_fxAccumDt + ((dt > 0.0f && dt < 0.1f) ? dt : 0.0f));
		if (rwCam) reinterpret_cast<void(__thiscall *)(void *, void *)>(0x004A9140u)(reinterpret_cast<void *>(0x00A9AE80u), rwCam);
		return;
	}
	const float totalDt = dt + g_fxAccumDt;
	g_fxAccumDt = 0.0f;
	if (auto f = reinterpret_cast<FxUpdateFn>(g_guards[28].origTarget))
		f(self, rwCam, totalDt);
}

void __cdecl GuardGameProcessEvent()
{
	const int depth = g_inGpEventGuard++;
	if (depth > 0) {
		const int idx = (depth < g_gpEventChainLen) ? depth : (g_gpEventChainLen - 1);
		if (idx >= 0 && g_gpEventChain[idx]) g_gpEventChain[idx]();
		--g_inGpEventGuard;
		return;
	}
	SubtickGpEventInvoke((g_gpEventChainLen > 0) ? g_gpEventChain[0] : nullptr, g_inSimOnlyTick != 0);
	--g_inGpEventGuard;
}
void __cdecl HookedUpdatePads() { SubtickScrollBeforeUpdatePads(); if (auto f = reinterpret_cast<VoidFn>(g_guards[30].origTarget)) f(); SubtickScrollAfterUpdatePads(g_inSimOnlyTick != 0, g_lastRenderSubmitHz); }

void __cdecl HookedTimerUpdateVariables(float timeElapsed)
{
	auto origFn = reinterpret_cast<TimerUpdateVarsFn>(g_guards[6].origTarget);
	if (!origFn) return;
	int gameState = 0;
	__try { gameState = *reinterpret_cast<const int *>(kGameStateAddr); } __except (EXCEPTION_EXECUTE_HANDLER) {}
	if (gameState == 9 && g_inHookedIdle == 0 && g_idleRechainCount < 8) {
		if (++g_bypassedIdleFrames >= 5) { g_bypassedIdleFrames = 0; ++g_idleRechainCount; InstallIdleHook(); }
	} else { g_bypassedIdleFrames = 0; }
	g_lastTimerUpdateQpc = QpcNow();
	if (!g_subtickActive || !(timeElapsed > 0.0f)) { ResetTimerCarry(); origFn(timeElapsed); return; }
	uint32_t prevMs = 0, prevNC = 0, msRatio = 0;
	__try {
		prevMs = *reinterpret_cast<const uint32_t *>(kTimerTimeInMsAddr);
		prevNC = *reinterpret_cast<const uint32_t *>(kTimerTimeInMsNonClipAddr);
		msRatio = *reinterpret_cast<const uint32_t *>(kTimerMsRatioAddr);
	} __except (EXCEPTION_EXECUTE_HANDLER) { origFn(timeElapsed); return; }
	origFn(timeElapsed);
	if (msRatio == 0u) return;

	__try {
		const bool paused = (*reinterpret_cast<const uint8_t *>(kUserPauseAddr) != 0) ||
		                    (*reinterpret_cast<const uint8_t *>(kCodePauseAddr) != 0);
		double dtMs = static_cast<double>(timeElapsed) / static_cast<double>(msRatio);
		if (dtMs > 300.0) dtMs = 300.0;
		const float rawScale = *reinterpret_cast<const float *>(kTimerTimeScaleAddr);
		const double timeScale = (rawScale > 0.0f && rawScale <= 4.0f) ? static_cast<double>(rawScale) : 1.0;

		if (!paused) {
			const uint32_t curMs = *reinterpret_cast<const uint32_t *>(kTimerTimeInMsAddr);
			const uint32_t addMs = curMs - prevMs;
			if (addMs <= 300u) {
				g_timerFracMs += dtMs * timeScale - static_cast<double>(addMs);
				if (g_timerFracMs >= 1.0) {
					const uint32_t c = static_cast<uint32_t>(g_timerFracMs);
					g_timerFracMs -= static_cast<double>(c);
					*reinterpret_cast<uint32_t *>(kTimerTimeInMsAddr) = curMs + c;
				}
				if (g_timerFracMs < -2.0 || g_timerFracMs > 10.0) g_timerFracMs = 0.0;
			}

			uint32_t curNC = *reinterpret_cast<const uint32_t *>(kTimerTimeInMsNonClipAddr);
			const uint32_t addNC = curNC - prevNC;
			if (addNC <= 300u) {
				g_timerNonClipFracMs += dtMs - static_cast<double>(addNC);
				if (g_timerNonClipFracMs >= 1.0) {
					const uint32_t c = static_cast<uint32_t>(g_timerNonClipFracMs);
					g_timerNonClipFracMs -= static_cast<double>(c);
					curNC += c;
					*reinterpret_cast<uint32_t *>(kTimerTimeInMsNonClipAddr) = curNC;
				}
				if (g_timerNonClipFracMs < -2.0 || g_timerNonClipFracMs > 10.0) g_timerNonClipFracMs = 0.0;
			}
			if (curNC == prevNC) {
				*reinterpret_cast<uint32_t *>(kTimerTimeInMsNonClipAddr) = prevNC + 1u;
				g_timerNonClipFracMs -= 1.0;
			}
		}

		const uint32_t curP = *reinterpret_cast<const uint32_t *>(kTimerTimeInMsPauseAddr);
		if (g_hasLastPauseMs) {
			const uint32_t addP = curP - g_lastPauseMs;
			if (addP <= 300u) {
				g_timerPauseFracMs += dtMs - static_cast<double>(addP);
				if (g_timerPauseFracMs >= 1.0) {
					const uint32_t c = static_cast<uint32_t>(g_timerPauseFracMs);
					g_timerPauseFracMs -= static_cast<double>(c);
					*reinterpret_cast<uint32_t *>(kTimerTimeInMsPauseAddr) = curP + c;
					g_lastPauseMs = curP + c;
				} else {
					g_lastPauseMs = curP;
				}
				if (g_timerPauseFracMs < -2.0 || g_timerPauseFracMs > 10.0) g_timerPauseFracMs = 0.0;
			} else {
				g_lastPauseMs = curP;
			}
		} else {
			g_lastPauseMs = curP;
			g_hasLastPauseMs = true;
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {
	}
}

void PrepareDuckProcessPed(void *task, void *ped)
{
	__try {
		if (!task || !ped || ped != static_cast<void *>(GetLocalPlayerPed())) return;
		const auto *p = static_cast<const uint8_t *>(ped);
		if (!(*reinterpret_cast<const float *>(p + 0x540) >= 1.0f)) return;
		auto *t = static_cast<uint8_t *>(task);
		const auto *moveAnim = *reinterpret_cast<const uint8_t *const *>(t + 0x14);
		const bool isRolling = (moveAnim && reinterpret_cast<uintptr_t>(moveAnim) >= 0x10000u) &&
		                       ((*reinterpret_cast<const uint16_t *>(moveAnim + 0x2C) == 0x39u) ||
		                        (*reinterpret_cast<const uint16_t *>(moveAnim + 0x2C) == 0x3Bu));
		if (isRolling) ResetDuckLatch();
		if (t[0x18]) { ResetDuckLatch(); return; }
		const int64_t now = QpcNow();
		if (t[0x1A]) {
			g_duckDwellUntilQpc = now + (g_qpcFreq * kDuckMinDwellUs) / 1000000LL;
			g_duckPendingDuck = g_duckPendingSprint = g_duckPendingJump = false;
			g_duckCdLastQpc = now;
			return;
		}
		if (t[0x19]) { ResetDuckLatch(); return; }
		if (t[0x1B]) { g_duckCdLastQpc = now; return; }
		// CTaskSimpleDuck::ProcessPed (0x6945DE) uses signed post-decrement: if (m_CountDownFrames-- == 0 && MakeAbortable(ped)).
		// When rolling, MakeAbortable returns false so 0 wraps to -1 (0xFF); never throttle negative values at 60 Hz (4.22s freeze!),
		// instead hold at 0 so MakeAbortable retries immediately the moment the roll animation finishes.
		const int8_t cd = static_cast<int8_t>(t[0x25]);
		if (cd <= 0) {
			if (cd < 0) t[0x25] = 0u;
			g_duckCdLastQpc = now;
			return;
		}
		const int64_t step = (g_qpcFreq * kVanillaTaskStepUs) / 1000000LL;
		if (g_duckCdLastQpc == 0) g_duckCdLastQpc = now;
		const int64_t el = now - g_duckCdLastQpc;
		if (el < step) {
			if (cd < 16) t[0x25] = static_cast<uint8_t>(cd + 1);
		} else {
			g_duckCdLastQpc = (el > step * 3) ? now : (g_duckCdLastQpc + step);
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {}
}

uint8_t __fastcall HookedDuckProcessPed(void *task, void *, void *ped)
{
	if (g_subtickClampDuck) PrepareDuckProcessPed(task, ped);
	auto fn = reinterpret_cast<TaskProcessPedFn>(g_duckOrigTarget);
	return fn ? fn(task, ped) : 1u;
}

uint8_t HandleDuckedStandup(void *pad, int idx, bool &pending)
{
	auto orig = reinterpret_cast<PadBoolFn>(g_guards[idx].origTarget);
	const uint8_t pressed = orig ? orig(pad) : 0u;
	if (!g_subtickClampDuck || pad != reinterpret_cast<void *>(kPad0Addr)) return pressed;
	if (g_duckDwellUntilQpc > 0) {
		if (QpcNow() < g_duckDwellUntilQpc) {
			if (pressed) pending = true;
			return 0u;
		}
		g_duckDwellUntilQpc = 0;
	}
	if (pending) { ResetDuckLatch(); return 1u; }
	return pressed;
}

uint8_t __fastcall HookedDuckedDuckJustDown(void *pad, void *) { return HandleDuckedStandup(pad, 7, g_duckPendingDuck); }
uint8_t __fastcall HookedDuckedGetSprint(void *pad, void *)    { return HandleDuckedStandup(pad, 8, g_duckPendingSprint); }
uint8_t __fastcall HookedDuckedJumpJustDown(void *pad, void *) { return HandleDuckedStandup(pad, 9, g_duckPendingJump); }

PlayerSyncSnapshot CapturePlayerSyncSnapshot()
{
	PlayerSyncSnapshot s{};
	__try {
		const uint8_t *ped = GetLocalPlayerPed();
		if (!ped || !*reinterpret_cast<void *const *>(ped + 0x18)) return s;
		if (!(*reinterpret_cast<const float *>(ped + 0x540) > 0.0f)) return s;
		const uint32_t pedFlags = *reinterpret_cast<const uint32_t *>(ped + 0x46C);
		s.isDucking = (pedFlags & 0x04000000u) != 0u;

		const auto *pad0 = reinterpret_cast<const uint8_t *>(kPad0Addr);
		s.stickX = *reinterpret_cast<const int16_t *>(pad0 + 0x00);
		s.stickY = *reinterpret_cast<const int16_t *>(pad0 + 0x02);
		uint8_t keys = 0;
		if (*reinterpret_cast<const int16_t *>(pad0 + 0x24) != 0) keys |= 0x01u; // Crouch
		if (*reinterpret_cast<const int16_t *>(pad0 + 0x0C) != 0) keys |= 0x02u; // Aim
		if (*reinterpret_cast<const int16_t *>(pad0 + 0x22) != 0) keys |= 0x04u; // Fire
		if (*reinterpret_cast<const int16_t *>(pad0 + 0x20) != 0) keys |= 0x08u; // Sprint
		if (*reinterpret_cast<const int16_t *>(pad0 + 0x1C) != 0) keys |= 0x10u; // Jump
		s.combatKeys = keys;

		const int8_t slot = *reinterpret_cast<const int8_t *>(ped + 0x718);
		s.activeSlot = slot;
		if (slot >= 0 && slot < 13)
			s.activeAmmo = *reinterpret_cast<const int32_t *>(ped + 0x5A0 + static_cast<size_t>(slot) * 0x1Cu + 0x08u);

		void *intel = *reinterpret_cast<void *const *>(ped + 0x47C);
		if (intel) {
			void *useGun = reinterpret_cast<GetTaskUseGunFn>(kPedIntelGetTaskUseGun)(intel);
			if (useGun)
				s.hasUseGunAnim = *reinterpret_cast<void *const *>(static_cast<const uint8_t *>(useGun) + 0x2C) != nullptr;
		}
		s.valid = true;
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		s.valid = false;
	}
	return s;
}

bool NeedsLocalSync(const PlayerSyncSnapshot &last, const PlayerSyncSnapshot &cur)
{
	if (!last.valid || !cur.valid) return false;
	return cur.isDucking != last.isDucking ||
	       cur.combatKeys != last.combatKeys ||
	       cur.stickX != last.stickX ||
	       cur.stickY != last.stickY ||
	       cur.hasUseGunAnim != last.hasUseGunAnim ||
	       cur.activeSlot != last.activeSlot ||
	       (cur.activeSlot == last.activeSlot && cur.activeAmmo < last.activeAmmo);
}

bool CanRunSubtickNow(bool allowVehicle = false)
{
	__try {
		if (*reinterpret_cast<const uint8_t *>(kMenuActiveAddr) != 0 || *reinterpret_cast<const int *>(kGameStateAddr) != 9 ||
		    *reinterpret_cast<const uint8_t *>(kUserPauseAddr) != 0 || *reinterpret_cast<const uint8_t *>(kCodePauseAddr) != 0 ||
		    *reinterpret_cast<const uint8_t *>(kCutsceneProcAddr) != 0) return false;
		if (HWND hwnd = *reinterpret_cast<const HWND *>(kHwndAddr)) {
			if (IsIconic(hwnd)) return false;
			if (HWND fg = GetForegroundWindow(); fg && fg != hwnd) {
				DWORD fgPid = 0; GetWindowThreadProcessId(fg, &fgPid);
				if (fgPid != GetCurrentProcessId()) return false;
			}
		}
		if (reinterpret_cast<CamGetFadeStatusFn>(kCamGetFadeStatusFn)(reinterpret_cast<void *>(kTheCameraObj)) == 2) return false;
		if (*reinterpret_cast<const uint16_t *>(kPad0Addr + 0x10Eu) != 0) return false;
		if (mc::IsGtaInputLocked() || mc::input::RawInputThread::Instance().IsAnyCursorVisible() ||
		    mc::input::Camera1000Hz::Instance().IsPadMouseBlocked()) return false;
		const uint8_t *ped = GetLocalPlayerPed();
		if (!ped || !(*reinterpret_cast<const float *>(ped + 0x540) > 0.0f)) return false;
		if (!allowVehicle && ((*reinterpret_cast<const uint32_t *>(ped + 0x46C) & 0x100u) != 0u) &&
		    (*reinterpret_cast<void *const *>(ped + 0x58C) != nullptr)) return false;
		return true;
	} __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool IsLocalPedSwimmingOnFoot()
{
	__try {
		const uint8_t *ped = GetLocalPlayerPed();
		if (!ped || (((*reinterpret_cast<const uint32_t *>(ped + 0x46C) & 0x100u) != 0u) && (*reinterpret_cast<void *const *>(ped + 0x58C) != nullptr))) return false;
		return ((*reinterpret_cast<const uint32_t *>(ped + 0x40) & 0x100u) != 0u);
	} __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool HasLocalPedSwimTask()
{
	__try {
		if (IsLocalPedSwimmingOnFoot()) return true;
		const uint8_t *ped = GetLocalPlayerPed();
		void *intel = ped ? *reinterpret_cast<void *const *>(ped + 0x47C) : nullptr;
		return intel && (reinterpret_cast<GetTaskUseGunFn>(kPedIntelGetTaskSwim)(intel) != nullptr);
	} __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void SyncRwObjectRootLtm(void *rwObj)
{
	if (!rwObj || reinterpret_cast<uintptr_t>(rwObj) < 0x10000u) return;
	auto *fr = static_cast<rw::RwFrame *>(static_cast<rw::RwObject *>(rwObj)->parent);
	if (!fr || reinterpret_cast<uintptr_t>(fr) < 0x10000u) return;
	rw::RwFrame *root = (fr->root && reinterpret_cast<uintptr_t>(fr->root) >= 0x10000u) ? fr->root : fr;
	reinterpret_cast<rw::RwMatrix *(__cdecl *)(rw::RwFrame *)>(mc::gta::kRwFrameGetLtm)(root);
}

uint8_t *GetLocalOrContactVeh(uint8_t *p)
{
	__try {
		if (!p || reinterpret_cast<uintptr_t>(p) < 0x10000u) return nullptr;
		if ((*reinterpret_cast<const uint32_t *>(p + 0x46C) & 0x100u) != 0u) {
			uint8_t *v = *reinterpret_cast<uint8_t **>(p + 0x58C);
			if (v && reinterpret_cast<uintptr_t>(v) >= 0x10000u) return v;
		}
		uint8_t *c = *reinterpret_cast<uint8_t **>(p + 0x584);
		if (c && reinterpret_cast<uintptr_t>(c) >= 0x10000u && (c[0x36] & 7u) == 2u) return c;
	} __except (EXCEPTION_EXECUTE_HANDLER) {}
	return nullptr;
}
void SyncEntityRootLtm(uint8_t *e, bool dirtyOnly = false)
{
	if (!e || !*reinterpret_cast<void *const *>(e + 0x18)) return;
	if (!dirtyOnly) reinterpret_cast<void(__thiscall *)(void *)>(kUpdateRwMatrix)(e);
	reinterpret_cast<void(__thiscall *)(void *)>(kUpdateRwFrame)(e);
	if (!dirtyOnly) SyncRwObjectRootLtm(*reinterpret_cast<void **>(e + 0x18));
}
void SyncLocalRootsPreRender(bool hasVeh, bool syncPed, bool dirtyVehOnly)
{
	__try {
		if (*reinterpret_cast<const uint8_t *>(kUserPauseAddr) != 0 || *reinterpret_cast<const uint8_t *>(kCodePauseAddr) != 0) return;
		uint8_t *p = GetLocalPlayerPed();
		if (syncPed) SyncEntityRootLtm(p);
		if (hasVeh) SyncEntityRootLtm(GetLocalOrContactVeh(p), dirtyVehOnly);
	} __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool CheckTeleportOrAreaStreamGrace(int64_t nowQpc)
{
	__try {
		const int32_t area = *reinterpret_cast<const int32_t *>(0x00B72914u);
		if (const uint8_t *ped = GetLocalPlayerPed()) {
			const float *mat = *reinterpret_cast<const float *const *>(ped + 0x14);
			const float *p   = (mat && reinterpret_cast<uintptr_t>(mat) >= 0x10000u) ? (mat + 12) : reinterpret_cast<const float *>(ped + 0x04);
			if (g_hasLastPedPos) {
				const float dx = p[0] - g_lastPedPos[0], dy = p[1] - g_lastPedPos[1], dz = p[2] - g_lastPedPos[2];
				const float maxTpD = (std::clamp)(250.0f * ((g_lastPedPosQpc > 0 && nowQpc > g_lastPedPosQpc && g_qpcFreq > 0) ? static_cast<float>(static_cast<double>(nowQpc - g_lastPedPosQpc) / static_cast<double>(g_qpcFreq)) : 0.0f), 15.0f, 65.0f);
				if ((dx * dx + dy * dy + dz * dz) > maxTpD * maxTpD || area != g_lastCurrArea) {
					g_streamGraceUntilQpc = nowQpc + (g_qpcFreq * 1500LL) / 1000LL; g_slowIdleLatch = false; g_slowIdleStreak = 0u; g_cpuBoundPed = false;
				}
			}
			g_lastPedPos[0] = p[0]; g_lastPedPos[1] = p[1]; g_lastPedPos[2] = p[2]; g_lastPedPosQpc = nowQpc;
			g_lastCurrArea = area; g_hasLastPedPos = true;
		}
		if (nowQpc >= g_streamGraceUntilQpc) return false;
		return (*reinterpret_cast<const int32_t *>(0x008E4CB8u) > 0) || ((g_streamGraceUntilQpc - nowQpc) > (g_qpcFreq * 1200LL) / 1000LL);
	} __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

__declspec(noinline) void CallForeignSafe(uintptr_t fn, void *thisPtr)
{
	if (!fn) return;
	__asm {
		mov  eax, fn
		mov  ecx, thisPtr
		push ebx
		push esi
		push edi
		call eax
		pop  edi
		pop  esi
		pop  ebx
	}
}

void RunSimOnlyIdle()
{
	auto *purgeFlag = reinterpret_cast<volatile uint8_t *>(kEnableReqListPurgeAddr);
	const uint8_t savedPurge = *purgeFlag;
	if (savedPurge) *purgeFlag = 0;
	bool changedCycleDis = false; SubtickScrollBeginSubtick(g_lastRenderSubmitHz >= 60u, changedCycleDis);
	InterlockedExchange(&g_inSimOnlyTick, 1);
	__try {
		CallForeignSafe(kTimerUpdateFn, nullptr);
		// Call stock CGame::Process during renderless subticks so 0x53E981 detours (MoonLoader, SAMPFUNCS,
		// Amazing/Arizona UI & plugin-sdk gameProcessEvent) run once per Present() in origIdle() with zero duplicate draw queues.
		CallForeignSafe(kGameProcessFn, nullptr);
		const int64_t nowAudio = QpcNow();
		if (ShouldRunSubtickAudioService(nowAudio, g_lastAudioServiceQpc, g_qpcFreq)) {
			g_lastAudioServiceQpc = nowAudio;
			CallForeignSafe(kAudioEngineServiceFn, reinterpret_cast<void *>(kAudioEngineObj));
		}
	} __finally {
		InterlockedExchange(&g_inSimOnlyTick, 0); SubtickScrollEndSubtick(changedCycleDis);
		if (savedPurge && *purgeFlag == 0) *purgeFlag = savedPurge;
	}
}

void SyncLocalPedAndVehHierarchy(bool isPreRender)
{
	__try {
		if (*reinterpret_cast<const uint8_t *>(kUserPauseAddr) == 0 && *reinterpret_cast<const uint8_t *>(kCodePauseAddr) == 0) {
			uint8_t *player = GetLocalPlayerPed();
			if (player && *reinterpret_cast<void *const *>(player + 0x18)) {
				void *clump = *reinterpret_cast<void **>(player + 0x18);
				void *intel = *reinterpret_cast<void *const *>(player + 0x47C);
				reinterpret_cast<void(__thiscall *)(void *)>(kUpdateRwMatrix)(player);
				reinterpret_cast<void(__thiscall *)(void *)>(kUpdateRwFrame)(player);
				void *swimTask = intel ? reinterpret_cast<GetTaskUseGunFn>(kPedIntelGetTaskSwim)(intel) : nullptr;
				if (swimTask && !isPreRender)
					reinterpret_cast<void(__thiscall *)(void *, void *)>(kTaskSwimApplyRollAndPitch)(swimTask, player);
				const bool skipSlope = (swimTask != nullptr) || (intel != nullptr && (
					(reinterpret_cast<GetTaskUseGunFn>(kPedIntelGetTaskJetPack)(intel) != nullptr) ||
					(reinterpret_cast<GetTaskUseGunFn>(kPedIntelGetTaskInAir)(intel) != nullptr)));
				auto *ikFlags = reinterpret_cast<uint32_t *>(player + 0x528);
				if (skipSlope) *ikFlags &= ~0x08u;
				else if ((*ikFlags & 0x08u) != 0u) {
					reinterpret_cast<void(__thiscall *)(void *)>(kPedIkPitchForSlope)(player + 0x50C);
					if (isPreRender) *ikFlags &= ~0x08u; // prevent CPed::PreRenderAfterTest from double-applying slope pitch
				}
				SyncRwObjectRootLtm(clump);
				*reinterpret_cast<uint32_t *>(player + 0x474) |= 0x400u;
				reinterpret_cast<void(__thiscall *)(void *)>(kUpdateRpHAnim)(player);
				if (*reinterpret_cast<const uint16_t *>(player + 0x22) == 0u)
					reinterpret_cast<void(__cdecl *)(void *)>(kShoulderBoneRotation)(clump);
				if (!isPreRender && intel) reinterpret_cast<void(__thiscall *)(void *)>(kPedIntelAfterPreRender)(intel);
				if (uint8_t *veh = GetLocalOrContactVeh(player); veh && *reinterpret_cast<void *const *>(veh + 0x18)) {
					reinterpret_cast<void(__thiscall *)(void *)>(kUpdateRwMatrix)(veh);
					reinterpret_cast<void(__thiscall *)(void *)>(kUpdateRwFrame)(veh);
					SyncRwObjectRootLtm(*reinterpret_cast<void **>(veh + 0x18));
				}
			}
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {
	}
}

void RunPlayerPostSimStep() { SyncLocalPedAndVehHierarchy(false); }

// Only completed full Idle calls count as frames. A renderless tick must never raise the measured world rate.
void NativeFullIdle()
{
	SentinelOnHealthyFrame();
	static int64_t start = 0;
	static uint32_t frames = 0;
	const int64_t now = QpcNow();
	if (!start) start = now;
	++frames;
	if ((frames & 63u) == 1u) InstallDsoundAplCache();
	const int64_t elapsed = now - start;
	if (elapsed < g_qpcFreq) return;
	const double seconds = static_cast<double>(elapsed) / static_cast<double>(g_qpcFreq);
	g_nativeFullHz = static_cast<float>(frames / seconds);
	static DWORD lastLog = 0;
	const DWORD ms = GetTickCount();
	if (!lastLog || ms - lastLog >= 5000u) {
		LogInfo("Native D3D9 STAT: fullIdle=%.1fHz simOnly=%.1fHz target=%uHz rawPackets=%u",
		        g_nativeFullHz, g_nativeSubticks / seconds, GetSubtickTargetHz(), input::RawInputThread::Instance().TakePacketCount());
		lastLog = ms;
	}
	start = now;
	frames = g_nativeSubticks = 0;
}

void __cdecl HookedIdle(void *param)
{
	const int depth = g_inHookedIdle++;
	if (depth > 0) {
		const int idx = (depth < g_idleChainLen) ? depth : (g_idleChainLen - 1);
		if (idx >= 0 && g_idleChain[idx]) g_idleChain[idx](param);
		--g_inHookedIdle;
		return;
	}

	const uintptr_t curSiteTarget = ReadRel32Target(kIdleCallSite, 0xE8u);
	if (curSiteTarget != 0 && curSiteTarget != reinterpret_cast<uintptr_t>(&HookedIdle) && g_idleRechainCount < 8) {
		IdleFn inner = (g_idleChainLen > 0) ? g_idleChain[0] : nullptr;
		InterlockedExchange(&g_subtickActive, 0); InterlockedExchange(&g_subtickDownsample, 0); InterlockedExchange(&g_subtickClampDuck, 0);
		g_lastActiveMode = 0; ResetClocks();
		if (inner) inner(param);
		++g_idleRechainCount; InstallIdleHook(); --g_inHookedIdle;
		return;
	}

	IdleFn origIdle = (g_idleChainLen > 0) ? g_idleChain[0] : nullptr;
	if (!origIdle) { --g_inHookedIdle; return; }

	const uint32_t simHz = g_cfg.simHz, capFps = GetMaxFps(), pedTickHz = g_cfg.pedTickHz;
	const int64_t  now0 = QpcNow();
	const uint32_t effBaseHz = (simHz > 0u) ? simHz : ((capFps > 0u) ? capFps : 100u);
	const bool wantDown = g_cfg.decoupledTick && (param != nullptr) && (simHz > 0u) && (capFps > 0u) && (simHz > capFps);
	// Cap in-vehicle, vehicle-bed/roof contact & swimming physics subticks to <= 100 Hz: GTA:SA CAutomobile::ProcessSuspension +
	// CPed::ProcessEntityCollision + FramerateVigilante buzz/stumble above 100 Hz (full PedTick resumes on foot!).
	const uint32_t effPedHz = (GetLocalOrContactVeh(GetLocalPlayerPed()) != nullptr || IsLocalPedSwimmingOnFoot()) ? (std::min)(pedTickHz, 100u) : pedTickHz;
	const float measHz = g_nativeD3D9 ? g_nativeFullHz : DecoupledLoop::Instance().MeasuredSimHz();
	if (effPedHz > 0u) {
		const float refHz = static_cast<float>((std::min)(effPedHz, effBaseHz));
		if (measHz > 1.0f && measHz < refHz * 0.85f) g_cpuBoundPed = true;
		else if (measHz >= refHz * 0.95f) g_cpuBoundPed = false;
	} else { g_cpuBoundPed = false; }
	if (g_lastFullIdleDurQpc > (g_qpcFreq * 12LL) / 1000LL) {
		g_fastIdleStreak = 0u; if (g_slowIdleStreak < 255u && ++g_slowIdleStreak >= 3u) g_slowIdleLatch = true;
	} else if (g_lastFullIdleDurQpc > 0 && g_lastFullIdleDurQpc < (g_qpcFreq * 9500LL) / 1000000LL) {
		g_slowIdleStreak = 0u; if (g_fastIdleStreak < 255u && ++g_fastIdleStreak >= 15u) g_slowIdleLatch = false;
	}
	const bool streamGrace = CheckTeleportOrAreaStreamGrace(now0);
	const bool canSubDown  = wantDown && !streamGrace && CanRunSubtickNow(false);
	const bool canSubPed   = !streamGrace && CanRunSubtickNow(true);
	if (!canSubPed) { g_slowIdleLatch = false; g_slowIdleStreak = 0u; g_cpuBoundPed = false; }
	const bool forcedLowTick = (effPedHz > 0u) && (simHz > 0u) && (simHz < effPedHz);
	const bool wantSubForCpu = (measHz > 1.0f) ? (measHz < static_cast<float>(effPedHz) * 0.90f) : (effPedHz >= effBaseHz);
	const bool worldSlow = forcedLowTick || (effPedHz > effBaseHz) || (wantSubForCpu && (g_cpuBoundPed || WasWorldBudgetClampedRecently() || g_slowIdleLatch));
	const bool modeDown    = wantDown && canSubDown;
	const bool modePedTick = !modeDown && (g_nativeD3D9 || g_cfg.cameraInterp) && (param != nullptr) && (effPedHz > 0u) && worldSlow && canSubPed;
	if (!modeDown && !modePedTick) {
		const bool wasActive = (g_subtickActive != 0);
		if (wasActive) InterlockedExchange(&g_subtickExiting, 1);
		InterlockedExchange(&g_subtickDownsample, 0); InterlockedExchange(&g_subtickClampDuck, 0);
		g_lastActiveMode = 0; ResetClocks(); origIdle(param); SubtickScrollObserveSlot(false);
		if (g_nativeD3D9) NativeFullIdle();
		if (InterlockedExchange(&g_subtickExiting, 0) != 0 || !wasActive) {
			InterlockedExchange(&g_subtickActive, 0);
			if (wasActive && !g_nativeD3D9) mc::retained::DeactivateLocalLivePose();
		}
		--g_inHookedIdle; return;
	}
	const uint32_t activeMode = modeDown ? 1u : 2u, targetSimHz = modeDown ? simHz : effPedHz;
	const uint32_t pedRenderHz = forcedLowTick
		? ((capFps > 0u) ? (std::min)(capFps, simHz) : simHz)
		: ((capFps > 0u) ? (std::min)(capFps, (std::max)(effBaseHz, 60u)) : (std::max)(effBaseHz, 60u));
	const uint32_t renderSubmitHz = modeDown ? capFps : pedRenderHz;
	if (activeMode != g_lastActiveMode || targetSimHz != g_lastTargetSimHz || renderSubmitHz != g_lastRenderSubmitHz) {
		g_lastActiveMode = activeMode; g_lastTargetSimHz = targetSimHz; g_lastRenderSubmitHz = renderSubmitHz; ResetClocks();
	}

	InterlockedExchange(&g_subtickExiting, 0);
	InterlockedExchange(&g_subtickActive, 1);
	InterlockedExchange(&g_subtickDownsample, modeDown ? 1 : 0);
	InterlockedExchange(&g_subtickClampDuck, (modeDown || (modePedTick && targetSimHz > 100u)) ? 1 : 0);
	if (g_gpEventRechainCount < 8) {
		const uintptr_t curGp = ReadRel32Target(kCallGameProcessEvent, 0xE8u);
		if (curGp != 0 && curGp != reinterpret_cast<uintptr_t>(&GuardGameProcessEvent)) { ++g_gpEventRechainCount; InstallGpEventGuard(); }
	}
	const int64_t renderInterval = g_qpcFreq / static_cast<int64_t>(renderSubmitHz);
	const int64_t minSafeTicks = (g_qpcFreq * kMinSafeSimUs) / 1000000LL, renderHeadroom = (g_qpcFreq * kRenderHeadroomUs) / 1000000LL;
	const int64_t simInterval = (std::max)(minSafeTicks, g_qpcFreq / static_cast<int64_t>(targetSimHz));
	const int64_t gridInterval = (std::min)(simInterval, renderInterval);

	if (g_nextSimQpc == 0 || g_nextRenderQpc == 0) { g_nextSimQpc = now0; g_nextRenderQpc = now0; g_simTicksSinceRender = 0; }
	const int64_t lastTimerQpc = (g_lastTimerUpdateQpc > g_lastTickQpc) ? g_lastTimerUpdateQpc : g_lastTickQpc;
	const int maxSubticks = (std::min)(64, (std::max)(2, static_cast<int>(targetSimHz / renderSubmitHz) + 2));
	const SubtickStepDecision step = DecideSubtickStep(
		now0, g_nextSimQpc, g_nextRenderQpc, lastTimerQpc, minSafeTicks,
		gridInterval, renderInterval, g_emaSubDurQpc, renderHeadroom, g_simTicksSinceRender, maxSubticks);
	const bool dueForRender = step.dueForRender;

	if (step.waitTargetQpc > now0) PacerWaitUntil(step.waitTargetQpc);
	if (dueForRender) {
		const int64_t tStart = QpcNow();
		g_simTicksSinceRender = 0;
		g_lastTickQpc = tStart;
		g_lastAudioServiceQpc = tStart;
		origIdle(param); SubtickScrollObserveSlot(false);
		if (g_nativeD3D9) NativeFullIdle();
		const int64_t tEnd = QpcNow();
		g_lastFullIdleDurQpc = tEnd - tStart;
		g_lastSyncedSnap = CapturePlayerSyncSnapshot();
		AdvanceSubtickAfterFullIdle(modePedTick, targetSimHz, effBaseHz, renderSubmitHz, g_qpcFreq,
		                            tStart, tEnd, g_lastFullIdleDurQpc, simInterval, renderInterval, gridInterval,
		                            minSafeTicks, renderHeadroom, g_emaSubDurQpc, g_heavySubProbe,
		                            g_nextRenderQpc, g_nextSimQpc);
		--g_inHookedIdle;
		return;
	}

	const int64_t simStart = QpcNow();
	g_lastTickQpc = simStart;
	RunSimOnlyIdle(); SubtickScrollObserveSlot(true);
	RunPlayerPostSimStep();
	if (g_nativeD3D9) {
		++g_nativeSubticks;
	} else {
		auto &cam = mc::input::Camera1000Hz::Instance();
		cam.PublishSubtickCamera(gridInterval);
		const int64_t rawSubPub = cam.LastSubPublishQpc();
		if (rawSubPub >= simStart) {
			const int64_t subPer = cam.LastSubPeriodQpc();
			mc::retained::PublishLocalLivePose((subPer > 0) ? subPer : gridInterval, true, rawSubPub, false, cam.LastSubSnapped());
		}
	}
	const int64_t subDur = QpcNow() - simStart;
	g_emaSubDurQpc = UpdateSubtickEmaDur(g_emaSubDurQpc, subDur, renderInterval, g_qpcFreq);
	const PlayerSyncSnapshot curSnap = CapturePlayerSyncSnapshot();
	const bool needsSync = NeedsLocalSync(g_lastSyncedSnap, curSnap);
	bool inVeh = false;
	if (modePedTick) {
		const uint8_t *lp = GetLocalPlayerPed();
		if (lp) inVeh = ((*reinterpret_cast<const uint32_t *>(lp + 0x46C) & 0x100u) != 0u) && (*reinterpret_cast<void *const *>(lp + 0x58C) != nullptr);
	}
	const int64_t vehSyncInterval = (g_qpcFreq * 20LL) / 1000LL; // cap vehicle SA-MP sync at <= 50 Hz (zero DrunkLevel/packet spam)
	const bool inVehSync = inVeh && ((simStart - g_lastVehSyncQpc) >= vehSyncInterval);
	if (needsSync || inVehSync) {
		if (mc::SampSyncLocalPlayer()) {
			g_lastSyncedSnap = curSnap;
			if (inVehSync) g_lastVehSyncQpc = simStart;
		} else if (needsSync && g_lastFullIdleDurQpc <= renderInterval) {
			g_nextRenderQpc = simStart;
		}
	}
	if (SubtickScrollHasPending() && g_lastFullIdleDurQpc <= renderInterval) g_nextRenderQpc = simStart;
	++g_simTicksSinceRender;
	g_nextSimQpc = (simStart - g_nextSimQpc > gridInterval / 2LL) ? (simStart + gridInterval) : (g_nextSimQpc + gridInterval);
	--g_inHookedIdle;
}

bool InstallIdleHook()
{
	__try {
		const uintptr_t cur = ReadRel32Target(kIdleCallSite, 0xE8u);
		if (cur == 0) return false;
		if (cur == reinterpret_cast<uintptr_t>(&HookedIdle)) { g_idleHookInstalled = true; return true; }
		int existing = -1;
		for (int i = 0; i < g_idleChainLen; ++i)
			if (reinterpret_cast<uintptr_t>(g_idleChain[i]) == cur) { existing = i; break; }
		if (existing < 0 && g_idleChainLen >= kMaxChain) return false;
		DWORD oldProt = 0;
		if (!VirtualProtect(reinterpret_cast<void *>(kIdleCallSite), 5, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
		if (existing >= 0) {
			if (existing > 0) {
				memmove(&g_idleChain[0], &g_idleChain[existing], static_cast<size_t>(g_idleChainLen - existing) * sizeof(IdleFn));
				g_idleChainLen -= existing;
			}
		} else {
			if (g_idleChainLen > 0) memmove(&g_idleChain[1], &g_idleChain[0], static_cast<size_t>(g_idleChainLen) * sizeof(IdleFn));
			g_idleChain[0] = reinterpret_cast<IdleFn>(cur);
			++g_idleChainLen;
		}
		MemoryBarrier();
		const int32_t newRel = static_cast<int32_t>(reinterpret_cast<intptr_t>(&HookedIdle) - static_cast<intptr_t>(kIdleCallSite + 5u));
		memcpy(reinterpret_cast<void *>(kIdleCallSite + 1u), &newRel, 4);
		FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void *>(kIdleCallSite), 5);
		VirtualProtect(reinterpret_cast<void *>(kIdleCallSite), 5, oldProt, &oldProt);
		g_idleHookInstalled = true;
		return true;
	} __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool InstallGpEventGuard()
{
	__try {
		const uintptr_t cur = ReadRel32Target(kCallGameProcessEvent, 0xE8u);
		if (cur == 0) return false;
		if (cur == reinterpret_cast<uintptr_t>(&GuardGameProcessEvent)) { g_gpEventInstalled = true; return true; }
		int existing = -1;
		for (int i = 0; i < g_gpEventChainLen; ++i)
			if (reinterpret_cast<uintptr_t>(g_gpEventChain[i]) == cur) { existing = i; break; }
		DWORD oldProt = 0;
		if ((existing < 0 && g_gpEventChainLen >= kMaxChain) ||
		    !VirtualProtect(reinterpret_cast<void *>(kCallGameProcessEvent), 5, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
		if (existing > 0) {
			memmove(&g_gpEventChain[0], &g_gpEventChain[existing], static_cast<size_t>(g_gpEventChainLen - existing) * sizeof(VoidFn));
			g_gpEventChainLen -= existing;
		} else if (existing < 0) {
			if (g_gpEventChainLen > 0) memmove(&g_gpEventChain[1], &g_gpEventChain[0], static_cast<size_t>(g_gpEventChainLen) * sizeof(VoidFn));
			g_gpEventChain[0] = reinterpret_cast<VoidFn>(cur); ++g_gpEventChainLen;
		}
		MemoryBarrier();
		const int32_t newRel = static_cast<int32_t>(reinterpret_cast<intptr_t>(&GuardGameProcessEvent) - static_cast<intptr_t>(kCallGameProcessEvent + 5u));
		memcpy(reinterpret_cast<void *>(kCallGameProcessEvent + 1u), &newRel, 4);
		FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void *>(kCallGameProcessEvent), 5);
		VirtualProtect(reinterpret_cast<void *>(kCallGameProcessEvent), 5, oldProt, &oldProt);
		g_gpEventInstalled = true; return true;
	} __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

} // namespace

bool InstallSubtickEngine(bool nativeD3D9)
{
	if (!IsGta10US()) return false;
	g_nativeD3D9 = nativeD3D9;
	if (g_installed) return true;
	if (GetModuleHandleA("ModernTick.asi") != nullptr) { LogInfo("SubtickEngine: external ModernTick.asi detected -> deferring subtick hooks"); return false; }
	// Acquire the idle chain before patching subordinate calls. A conflicting owner must leave no partial timer hooks.
	if (!IsExecutableCodeAddr(ReadRel32Target(kIdleCallSite, 0xE8u)) || !InstallIdleHook()) {
		LogInfo("SubtickEngine: incompatible Idle site, skipped");
		return false;
	}
	LARGE_INTEGER f{}; QueryPerformanceFrequency(&f);
	g_qpcFreq = (f.QuadPart > 0) ? f.QuadPart : 10000000LL;
	if (timeBeginPeriod(1) == TIMERR_NOERROR) g_timerBoosted = true;
	if (HMODULE ntdll = GetModuleHandleA("ntdll.dll")) {
		g_ntSetTimerRes = reinterpret_cast<NtSetTimerResFn>(GetProcAddress(ntdll, "NtSetTimerResolution"));
		ULONG cur = 0;
		if (g_ntSetTimerRes && g_ntSetTimerRes(5000, TRUE, &cur) == 0) { g_ntTimerBoosted = true; if (cur > 0) g_actualTimerRes100ns = cur; }
	}
	if (HMODULE k32 = GetModuleHandleA("kernel32.dll")) {
		if (auto fn = reinterpret_cast<CreateWaitTimerExFn>(GetProcAddress(k32, "CreateWaitableTimerExW"))) {
			g_waitTimer = fn(nullptr, nullptr, kHiResTimerFlag, TIMER_ALL_ACCESS); g_highResTimer = (g_waitTimer != nullptr);
		}
	}
	if (!g_waitTimer) g_waitTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
	int nGuards = 0;
	for (auto &g : g_guards) {
		const uintptr_t orig = ReadRel32Target(g.site, g.opcode); DWORD oldProt = 0;
		if (!orig || !VirtualProtect(reinterpret_cast<void *>(g.site), 5, PAGE_EXECUTE_READWRITE, &oldProt)) continue;
		g.origTarget = orig;
		const int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(g.hookFn) - static_cast<intptr_t>(g.site + 5u));
		memcpy(reinterpret_cast<void *>(g.site + 1u), &rel, 4); FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void *>(g.site), 5);
		VirtualProtect(reinterpret_cast<void *>(g.site), 5, oldProt, &oldProt); g.installed = true; ++nGuards;
	}
	__try {
		const uintptr_t curDuck = *reinterpret_cast<const uintptr_t *>(kDuckProcessPedVtblSlot); DWORD oldProt = 0;
		if (curDuck != 0 && curDuck != reinterpret_cast<uintptr_t>(&HookedDuckProcessPed) &&
		    VirtualProtect(reinterpret_cast<void *>(kDuckProcessPedVtblSlot), 4, PAGE_READWRITE, &oldProt)) {
			g_duckOrigTarget = curDuck; *reinterpret_cast<uintptr_t *>(kDuckProcessPedVtblSlot) = reinterpret_cast<uintptr_t>(&HookedDuckProcessPed);
			VirtualProtect(reinterpret_cast<void *>(kDuckProcessPedVtblSlot), 4, oldProt, &oldProt); g_duckVtblInstalled = true;
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {}
	InstallGpEventGuard(); g_installed = true;
	LogInfo("SubtickEngine: installed (idle=%d guards=%d/%u duck=%d gp=%d hiRes=%d)",
	        g_idleHookInstalled ? 1 : 0, nGuards, static_cast<unsigned>(sizeof(g_guards) / sizeof(g_guards[0])),
	        g_duckVtblInstalled ? 1 : 0, g_gpEventInstalled ? 1 : 0, g_highResTimer ? 1 : 0);
	return true;
}

void ShutdownSubtickEngine()
{
	if (!g_nativeD3D9) mc::retained::ResetLocalLivePose();
	InterlockedExchange(&g_subtickActive, 0); InterlockedExchange(&g_subtickDownsample, 0); InterlockedExchange(&g_subtickClampDuck, 0);
	if (g_waitTimer) { CloseHandle(g_waitTimer); g_waitTimer = nullptr; }
	if (g_ntTimerBoosted && g_ntSetTimerRes) { ULONG cur = 0; g_ntSetTimerRes(5000, FALSE, &cur); g_ntTimerBoosted = false; }
	if (g_timerBoosted) { timeEndPeriod(1); g_timerBoosted = false; }
	g_subtickPaceSleepQpc = 0; g_installed = false;
}
bool IsSubtickEngineActive() { return g_subtickActive != 0; }
bool IsSubtickDownsampleActive() { return g_subtickDownsample != 0; }
uint32_t GetSubtickRenderHz() { return (g_subtickActive != 0) ? g_lastRenderSubmitHz : 0u; }
uint32_t GetSubtickTargetHz() { return (g_subtickActive != 0) ? g_lastTargetSimHz : 0u; }
bool IsInSimOnlyTick() { return g_inSimOnlyTick != 0; }
int64_t ConsumeSubtickPaceSleepQpc() { const int64_t v = g_subtickPaceSleepQpc; g_subtickPaceSleepQpc = 0; return v; }
bool IsSubtickExiting() { return InterlockedCompareExchange(&g_subtickExiting, 0, 0) != 0; }
bool ConsumeSubtickExit() { return InterlockedExchange(&g_subtickExiting, 0) != 0; }
void FinishSubtickExit() { InterlockedExchange(&g_subtickActive, 0); }

} // namespace mc::sim
