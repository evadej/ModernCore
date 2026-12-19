// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#include "sentinel.h"
#include "config.h"
#include "issue_reporter.h"
#include "log.h"
#include "patch.h"

#include <atomic>
#include <stdio.h>
#include <string.h>
#include <windows.h>

namespace mc {

namespace {

constexpr uint32_t kHealthyFrameThreshold = 15u;
constexpr uint32_t kHealthyTimeMs         = 3000u;
constexpr uint32_t kLowVaSoftThresholdMB  = 450u;
constexpr uint32_t kLowVaCritThresholdMB  = 260u;
constexpr DWORD    kVaSoftCooldownMs      = 15000u;
constexpr DWORD    kVaCritCooldownMs      = 5000u;

EnvInfo                   g_env{};
std::atomic<uint32_t>     g_level{static_cast<uint32_t>(DegradeLevel::kL2Passthrough)};
uint32_t                  g_consecutiveFails = 0;
uint32_t                  g_healthyFrames    = 0;
DWORD                     g_bootStartMs      = 0;
bool                      g_bootArmed        = false;
bool                      g_bootCleared      = false;
DWORD                     g_lastTdrMs        = 0;
uint32_t                  g_tdrCount         = 0;
DWORD                     g_lastVaTrimMs     = 0;
char                      g_phase[32]        = "BOOT";
char                      g_buildStamp[32]   = {};
char                      g_bootReason[160]  = {}; // [SimThread] immutable after DLL attach

const char *GetCurrentBuildStamp()
{
	if (g_buildStamp[0] != '\0')
		return g_buildStamp;
	HMODULE self = nullptr;
	if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                       reinterpret_cast<LPCSTR>(&GetCurrentBuildStamp), &self) && self) {
		const auto *base = reinterpret_cast<const uint8_t *>(self);
		const auto *dos  = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
		if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 && dos->e_lfanew < 0x10000) {
			const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
			if (nt->Signature == IMAGE_NT_SIGNATURE) {
				_snprintf_s(g_buildStamp, sizeof(g_buildStamp), _TRUNCATE, "%08X_%08X",
				            static_cast<unsigned>(nt->FileHeader.TimeDateStamp),
				            static_cast<unsigned>(nt->OptionalHeader.SizeOfImage));
				return g_buildStamp;
			}
		}
	}
	_snprintf_s(g_buildStamp, sizeof(g_buildStamp), _TRUNCATE, "%s_%s", __DATE__, __TIME__);
	return g_buildStamp;
}

bool FileExistsInExeDir(const char *name)
{
	char path[MAX_PATH] = {};
	if (GetModuleFileNameA(nullptr, path, MAX_PATH) == 0)
		return false;
	if (char *sl = strrchr(path, '\\'))
		*sl = '\0';
	char full[MAX_PATH] = {};
	_snprintf_s(full, sizeof(full), _TRUNCATE, "%s\\%s", path, name);
	return GetFileAttributesA(full) != INVALID_FILE_ATTRIBUTES;
}

void WriteStateFile(bool bootInProgress)
{
	char buf[320];
	const int n = _snprintf_s(buf, sizeof(buf), _TRUNCATE,
	                          "[State]\r\nBuild=%s\r\nBootInProgress=%d\r\nLastPhase=%s\r\nConsecutiveFails=%u\r\nAutoDemoteLevel=%u\r\n",
	                          GetCurrentBuildStamp(),
	                          bootInProgress ? 1 : 0, g_phase, g_consecutiveFails,
	                          g_level.load(std::memory_order_relaxed));
	if (n <= 0)
		return;
	HANDLE hf = CreateFileA(StatePath(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
	                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hf != INVALID_HANDLE_VALUE) {
		DWORD w = 0;
		WriteFile(hf, buf, static_cast<DWORD>(n), &w, nullptr);
		CloseHandle(hf);
		WritePrivateProfileStringA(nullptr, nullptr, nullptr, StatePath());
	}
}

} // namespace

uint32_t SentinelQueryFreeVaMB()
{
	MEMORYSTATUSEX ms{};
	ms.dwLength = sizeof(ms);
	if (!GlobalMemoryStatusEx(&ms))
		return 0;
	return static_cast<uint32_t>(ms.ullAvailVirtual / (1024ull * 1024ull));
}

void SentinelBootBegin()
{
	g_bootStartMs = GetTickCount();
	g_env.isGta10US     = IsGta10US();
	g_env.isLAA         = IsProcessLAA();
	g_env.hasLocalD3D9  = HasLocalD3D9Dll();
	g_env.hasArizona    = GetModuleHandleA("arizona.asi") != nullptr || FileExistsInExeDir("arizona.asi") ||
	                      FileExistsInExeDir("core.asi") || FileExistsInExeDir("_chat.asi");
	g_env.hasAmazing    = GetModuleHandleA("aggmain.asi") != nullptr || GetModuleHandleA("azmp.dll") != nullptr ||
	                      GetModuleHandleA("_agghandling.asi") != nullptr || FileExistsInExeDir("aggmain.asi") ||
	                      FileExistsInExeDir("azmp.dll");
	g_env.hasCoherentUi = GetModuleHandleA("cohtml.WindowsDesktop.dll") != nullptr ||
	                      GetModuleHandleA("radmir-hudloader.asi") != nullptr ||
	                      FileExistsInExeDir("cohtml.WindowsDesktop.dll") || FileExistsInExeDir("radmir-hudloader.asi");
	g_env.hasFLA        = GetModuleHandleA("$fastman92limitAdjuster.asi") != nullptr ||
	                      GetModuleHandleA("fastman92limitAdjuster.asi") != nullptr ||
	                      FileExistsInExeDir("$fastman92limitAdjuster.asi") ||
	                      FileExistsInExeDir("fastman92limitAdjuster.asi");
	g_env.hasModLoader  = GetModuleHandleA("modloader.asi") != nullptr || FileExistsInExeDir("modloader.asi");
	g_env.hasSAMPFUNCS  = GetModuleHandleA("SAMPFUNCS.asi") != nullptr || FileExistsInExeDir("SAMPFUNCS.asi");
	g_env.hasMoonLoader = GetModuleHandleA("MoonLoader.asi") != nullptr || FileExistsInExeDir("MoonLoader.asi");
	g_env.hasOBS        = GetModuleHandleA("graphics-hook32.dll") != nullptr;
	g_env.initFreeVaMB  = SentinelQueryFreeVaMB();

	// M1-M4 unlock L4 (Universal D3D11.1 + Retained 2-Phase Hi-Z + Skinned/Im3D + Decoupled 1000Hz) on 1.0 US.
	uint32_t target = g_env.isGta10US
		? static_cast<uint32_t>(DegradeLevel::kL4UniversalUltra)
		: static_cast<uint32_t>(DegradeLevel::kL2Passthrough);

	int prevBoot  = 0;
	int prevFails = 0;
	int prevLvl   = static_cast<int>(target);
	const char *prevPhase = "unknown";
	g_bootReason[0] = '\0';
	const char *curBuild = GetCurrentBuildStamp();
	if (GetFileAttributesA(StatePath()) != INVALID_FILE_ATTRIBUTES) {
		WritePrivateProfileStringA(nullptr, nullptr, nullptr, StatePath());
		char prevBuild[64] = {};
		GetPrivateProfileStringA("State", "Build", "", prevBuild, sizeof(prevBuild), StatePath());
		if (strcmp(prevBuild, curBuild) != 0) {
			WritePrivateProfileStringA(nullptr, nullptr, nullptr, StatePath());
			DeleteFileA(StatePath());
			LogInfo("Boot Sentinel: removed stale ModernCore.state from previous build ('%s' -> '%s')",
			        prevBuild[0] ? prevBuild : "legacy", curBuild);
		} else {
			prevBoot  = GetPrivateProfileIntA("State", "BootInProgress", 0, StatePath());
			prevFails = GetPrivateProfileIntA("State", "ConsecutiveFails", 0, StatePath());
			prevLvl   = GetPrivateProfileIntA("State", "AutoDemoteLevel", static_cast<int>(target), StatePath());
			if (prevBoot != 0) {
				char saved[32]{};
				GetPrivateProfileStringA("State", "LastPhase", "", saved, sizeof(saved), StatePath());
				// Never copy arbitrary contents of the state file into an automatic report.
				if (strcmp(saved, "INIT_D3D11") == 0) prevPhase = "INIT_D3D11";
				if (strcmp(saved, "INIT_D3D9") == 0) prevPhase = "INIT_D3D9";
				if (strcmp(saved, "RUNNING_D3D9") == 0) prevPhase = "RUNNING_D3D9";
				if (strcmp(saved, "RUNNING_M4") == 0) prevPhase = "RUNNING_M4";
			}
			if (prevBoot == 0) {
				WritePrivateProfileStringA(nullptr, nullptr, nullptr, StatePath());
				DeleteFileA(StatePath());
			}
		}
	}

	if (prevBoot != 0) {
		g_consecutiveFails = static_cast<uint32_t>(prevFails) + 1u;
		if (g_consecutiveFails >= 3u) {
			target = static_cast<uint32_t>(DegradeLevel::kL1PassiveSafe);
		} else if (g_consecutiveFails >= 2u) {
			target = (prevLvl > 1) ? static_cast<uint32_t>(prevLvl - 1) : 1u;
		}
	} else {
		g_consecutiveFails = 0;
	}

	// Even when a non-system d3d9.dll (Amazing's 3.8MB d3d9.dll, ENB, DXVK, ReShade) was already
	// loaded before ModernCore, D3D9Bridge loads system32/SysWOW64 d3d9.dll by full path and
	// redirects the game's IAT LoadLibraryA/GetProcAddress cleanly without dropping to L1.
	HMODULE loadedD3d9 = GetModuleHandleA("d3d9.dll");
	const bool localD3d9AlreadyLoaded = loadedD3d9 != nullptr && !IsSystemModulePath(loadedD3d9);

	if (!g_cfg.enabled) {
		target = static_cast<uint32_t>(DegradeLevel::kL1PassiveSafe);
		LogInfo("Boot Sentinel: disabled by config, overlay unavailable");
	} else if (prevBoot != 0) {
		const bool passive = target == static_cast<uint32_t>(DegradeLevel::kL1PassiveSafe);
		_snprintf_s(g_bootReason, sizeof(g_bootReason), _TRUNCATE,
		            "interrupted boots=%u prevPhase=%s prevLevel=L%d -> L%u%s",
		            g_consecutiveFails, prevPhase, prevLvl, target,
		            passive ? " Passive Safe-Mode, overlay unavailable for this launch" : "");
		if (g_consecutiveFails > 1u) LogWarn("Boot Sentinel: %s", g_bootReason);
		else LogInfo("Boot Sentinel: %s", g_bootReason);
	}
	if (localD3d9AlreadyLoaded && target > static_cast<uint32_t>(DegradeLevel::kL1PassiveSafe)) {
		LogInfo("Non-system d3d9.dll already loaded in memory -> bypassing automatically via system d3d9.dll");
	} else if (g_env.hasLocalD3D9 && target > static_cast<uint32_t>(DegradeLevel::kL1PassiveSafe)) {
		LogInfo("Local d3d9.dll detected on disk -> bypassing automatically via system d3d9.dll");
	}

	g_level.store(target, std::memory_order_release);
	// Do NOT arm BootInProgress=1 during DllMain before CreateDevice: third-party early crashes or
	// cancelled launches would falsely blame ModernCore and lock it into L1 Safe-Mode.
	// BootInProgress is armed only for the main device, including native D3D9.
	if (prevBoot != 0)
		WriteStateFile(false);

	LogInfo("Env: 1.0US=%d LAA=%d FreeVA=%uMB LocalD3D9=%d Arizona=%d Amazing=%d FLA=%d ModLoader=%d SF=%d Moon=%d OBS=%d -> Level=L%u",
	        g_env.isGta10US, g_env.isLAA, g_env.initFreeVaMB, g_env.hasLocalD3D9,
	        g_env.hasArizona, g_env.hasAmazing, g_env.hasFLA, g_env.hasModLoader, g_env.hasSAMPFUNCS,
	        g_env.hasMoonLoader, g_env.hasOBS, target);
	if (GetModuleHandleA("FramerateVigilante.SA.dll") != nullptr || FileExistsInExeDir("FramerateVigilante.SA.dll"))
		LogInfo("Env: FramerateVigilante.SA.dll detected (calls VirtualProtect per tick; ModernCore already handles FPS physics)");
}

void SentinelSetPhase(const char *phase)
{
	if (!phase)
		return;
	_snprintf_s(g_phase, sizeof(g_phase), _TRUNCATE, "%s", phase);
	if ((strcmp(phase, "INIT_D3D11") == 0 || strcmp(phase, "INIT_D3D9") == 0) && !g_bootCleared &&
	    g_level.load(std::memory_order_acquire) > static_cast<uint32_t>(DegradeLevel::kL1PassiveSafe)) {
		g_bootArmed   = true;
		g_bootStartMs = GetTickCount();
		WriteStateFile(true);
		return;
	}
	if (g_bootArmed && !g_bootCleared)
		WriteStateFile(true);
}

void SentinelOnHealthyFrame()
{
	HangWatchdogBeat();
	if (g_bootCleared)
		return;
	++g_healthyFrames;
	if (g_healthyFrames >= kHealthyFrameThreshold && (GetTickCount() - g_bootStartMs) >= kHealthyTimeMs) {
		g_bootCleared      = true;
		g_bootArmed        = false;
		g_consecutiveFails = 0;
		_snprintf_s(g_phase, sizeof(g_phase), _TRUNCATE, "RUNNING");
		WritePrivateProfileStringA(nullptr, nullptr, nullptr, StatePath());
		DeleteFileA(StatePath());
		LogInfo("Boot Sentinel: healthy (%u frames) -> cleared boot guard", g_healthyFrames);
	}
}

void SentinelPromoteToL5()
{
	uint32_t cur = static_cast<uint32_t>(DegradeLevel::kL4UniversalUltra);
	if (g_level.compare_exchange_strong(cur, static_cast<uint32_t>(DegradeLevel::kL5FullUltra),
	                                    std::memory_order_acq_rel)) {
		LogInfo("Tier-2 SA-MP 3D Text GPU + Parallel LOS active -> promoted L4 -> L5");
	}
}

void SentinelStepDown(const char *reason)
{
	const uint32_t cur = g_level.load(std::memory_order_acquire);
	const uint32_t next = (cur > 1u) ? (cur - 1u) : 1u;
	g_level.store(next, std::memory_order_release);
	RecordLifecycle(LifecycleEvent::Degrade, cur, next);
	LogWarn("Degrade L%u -> L%u: %s", cur, next, reason ? reason : "fault");
	WriteStateFile(g_bootArmed && !g_bootCleared);
	IssueReportNotifyBootOrDegradeAsync("[AUTO-DEGRADE]", reason ? reason : "stepdown");
}

void SentinelDisableQuiet()
{
	g_level.store(static_cast<uint32_t>(DegradeLevel::kL1PassiveSafe), std::memory_order_release);
	g_bootArmed   = false;
	g_bootCleared = true;
	WritePrivateProfileStringA(nullptr, nullptr, nullptr, StatePath());
	DeleteFileA(StatePath());
}

void SentinelOnTdr()
{
	const DWORD now = GetTickCount();
	if (g_lastTdrMs != 0 && (now - g_lastTdrMs) < 60000u)
		++g_tdrCount;
	else
		g_tdrCount = 1u;
	g_lastTdrMs = now;
	RecordLifecycle(LifecycleEvent::TdrRecovered, g_tdrCount, 0);
	if (g_tdrCount >= 2u)
		SentinelStepDown("2 TDRs within 60s");
}

bool SentinelTakeVaTrimRequest(uint32_t &outFreeVaMB)
{
	outFreeVaMB = SentinelQueryFreeVaMB();
	if (outFreeVaMB == 0u || outFreeVaMB >= kLowVaSoftThresholdMB)
		return false;
	const DWORD now = GetTickCount();
	const DWORD cd  = (outFreeVaMB < kLowVaCritThresholdMB) ? kVaCritCooldownMs : kVaSoftCooldownMs;
	if (g_lastVaTrimMs != 0u && (now - g_lastVaTrimMs) < cd)
		return false;
	g_lastVaTrimMs = now;
	return true;
}

DegradeLevel SentinelLevel()
{
	return static_cast<DegradeLevel>(g_level.load(std::memory_order_acquire));
}

bool SentinelHadPrevBootFail()
{
	return g_consecutiveFails > 0u;
}

const char *SentinelBootReason()
{
	return g_bootReason;
}

const EnvInfo &SentinelEnv()
{
	return g_env;
}

void SentinelShutdown()
{
	if (g_bootArmed && !g_bootCleared) {
		_snprintf_s(g_phase, sizeof(g_phase), _TRUNCATE, "EXIT");
		WritePrivateProfileStringA(nullptr, nullptr, nullptr, StatePath());
		DeleteFileA(StatePath());
		g_bootArmed = false;
	}
}

} // namespace mc
