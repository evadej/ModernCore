// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#pragma once

#include <stdint.h>

namespace mc {

struct Config {
	bool     enabled              = true;
	bool     nativeD3D9           = false; // Skip the D3D11 probe on legacy adapters.
	bool     allowTearing         = true;
	bool     asyncPresent         = true;
	bool     borderless           = false;
	bool     exclusiveFullscreen  = false; // True Exclusive Fullscreen (SetFullscreenState(TRUE); /mc fse)
	bool     fontAtlas            = true;
	bool     d3dxGpuCopy          = true;
	bool     mouseMoveThrottle    = true;
	bool     retainedStatic       = true;
	bool     retainedDynamic      = true;
	bool     retainedIm3D         = true;
	bool     hiZCulling           = true;
	uint32_t ambientOcclusion     = 0;     // Native D3D11 HBAO+: 0 = off (default), 1 = medium, 2 = high (NVIDIA HQ)
	bool     shaderFog            = true;  // D3D9 SM1.x/2.0 fixed-function fog on custom shaders (1 = on [default], restores fogdist on Amazing/mods)
	bool     decoupledTick        = true;
	bool     rawInput1000Hz       = true;  // Passive RawInput 1000-8000 Hz observer + LMB/RMB/+C click latching
	bool     cameraInterp         = true;  // True 3D GPU Reprojection: 0.0ms RawInput camera + GPU Sub-Tick Motion (ON by default; /mc cam)
	bool     worldTextGpu         = true;  // M5 Tier-2 GPU 3D labels + parallel LOS
	bool     refPoolFix           = true;  // Dynamic CReferences pool expansion + sliced prune (up to -30% CPU in crowds)
	bool     staticShadowCache    = true;  // Cache empty CShadows::StoreStaticShadow results (up to -60% CPU in mapping)
	bool     occlusionOff         = true;  // Disable 2004 PS2 CPU software occlusion (-5-19% CPU in dense city)
	bool     mathSse2             = true;  // SSE2 GTA:SA collision, CMatrix & Slerp/HAnim math (-15-20% Sim CPU)
	bool     arizonaCpuOpt        = true;  // Arizona RP ONLY: MinGW SJLJ TEB TLS fast-path + main-thread WinAPI caches
	bool     hudEnabled           = true;  // M6 Telemetry HUD (HudToggleKey / /mc hud)
	uint32_t hudToggleVk          = 0x7Bu; // VK_F12 default (configurable via HudToggleKey in ModernCore.ini)
	char     hudToggleKeyName[16] = "F12";
	uint32_t maxFps               = 0;     // 0 = uncapped
	uint32_t simHz                = 100;   // 100 Hz default (0 = uncapped 1:1 true FPS, or 20-1000 Hz)
	uint32_t pedTickHz            = 100;   // Local player physics tickrate (running/jumping/+C/driving): 100 default, 0 = off, or 20-1000 Hz (/mc pedtick)
	int32_t  serverFps            = 0;     // INI-only SA-MP DrunkLevel FPS reporter: 0 = SimHz (vanilla) [default], -1 = real RenderFPS (<=250), 1..10000 = custom FPS
	uint32_t autoDumpFrame        = 0;     // optional INI developer key: auto-trigger 1-frame dump at frame N
	bool     logEnabled           = true;
	bool     telemetry            = false;  // Anonymous crashes, FPS & 3-min background diagnostics (0 = completely off)
	bool     autoHitchReport      = false;
	bool     english              = false; // legacy mirror of language == 1
	uint8_t  language             = 0u;    // 0 = Russian (default), 1 = English, 2 = Chinese
};

extern Config g_cfg;

void InitPaths(void *hModule);
const char *PluginDir();
const char *PluginModulePath();
const char *IniPath();
const char *LogPath();
const char *PrevLogPath();
const char *StatePath();
const char *CrashLogPath();
const char *PendingCrashPath();

void LoadConfig();
void SaveConfig();
void ResetConfigDefaults();
bool ParseRate(const char *text, unsigned long minimum, unsigned long maximum, unsigned long &out);
uint32_t GetMaxFps();
void SetMaxFps(uint32_t fps, bool persistToIni);
uint32_t ParseKeyNameToVk(const char *str);
void FormatVkName(uint32_t vk, char *out, size_t cap);

// True only when decoupled sub-tick interpolation / 3D reprojection is actually active
// (CameraInterp enabled, SimHz > 0, and Render FPS cap is uncapped or above SimHz).
inline bool IsSubTickInterpActive()
{
	if (!g_cfg.cameraInterp || g_cfg.simHz == 0u)
		return false;
	const uint32_t cap = GetMaxFps();
	return (cap == 0u || cap > g_cfg.simHz);
}

// Resolves Sim-to-Render pacing:
// - cfgSimHz == 0: 1:1 True FPS (uncapped if capFps == 0, or exact 1:1 lock-step at capFps).
// - cfgSimHz > 0: Sim always runs at user's exact cfgSimHz (e.g. /mc tick 500 + /mc fps 100 -> 500 Hz Sim / 100 FPS Render via QPC Present pacing).
//   Only uses integer k:1 stride for ultra-low caps (< 60 FPS) to keep high-Hz physics without beat judder.
inline void ComputeSimPacing(uint32_t cfgSimHz, uint32_t capFps, uint32_t &outEffSimHz, uint32_t &outPresentStride)
{
	if (cfgSimHz == 0u) {
		outEffSimHz      = capFps;
		outPresentStride = (capFps > 0u) ? 1u : 0u;
		return;
	}
	const uint32_t baseSim = (cfgSimHz < 20u) ? 20u : ((cfgSimHz > 1000u) ? 1000u : cfgSimHz);
	if (capFps > 0u && capFps < 60u && capFps <= baseSim) {
		// Below 60 FPS (e.g. /fpslimit 30), keep high-Hz physics via exact integer k:1 stride (e.g. 90 Hz / 30 FPS = 3:1).
		uint32_t k = (baseSim + capFps / 2u) / capFps;
		if (k < 1u) k = 1u;
		const uint32_t maxSim = (baseSim > 120u) ? baseSim : 120u;
		if (k > 1u && k * capFps > maxSim) --k;
		outEffSimHz      = k * capFps;
		outPresentStride = k;
	} else {
		// Honor user's exact SimHz independently of MaxFps (e.g. 500 Hz Sim + 100 FPS visual cap).
		outEffSimHz      = baseSim;
		outPresentStride = 0u;
	}
}

} // namespace mc
