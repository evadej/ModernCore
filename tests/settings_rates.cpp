// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#pragma comment(lib, "build/obj/moderncore_test.lib")
#pragma comment(lib, "delayimp.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "kernel32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "winhttp.lib")
#include "core/config.cpp"
#include "ui/overlay_commands.cpp"
#include "sim/decoupled_loop.cpp"

static int failures;
static void Check(bool ok, const char *message)
{
	if (ok) return;
	++failures;
	printf("FAIL %s\n", message);
}

static bool LoadRates(const char *settings, unsigned version = 22)
{
	FILE *file = nullptr;
	if (fopen_s(&file, mc::g_iniPath, "wb")) return false;
	fprintf(file, "[ModernCore]\r\nConfigVersion=%u\r\n%s", version, settings);
	if (fclose(file)) return false;
	mc::LoadConfig();
	return true;
}

int main()
{
	using namespace mc;
	char tmp[MAX_PATH]{};
	if (!GetTempPathA(MAX_PATH, tmp) || !GetTempFileNameA(tmp, "mcr", 0, g_iniPath)) return 2;
	struct Cleanup { ~Cleanup() { DeleteFileA(g_iniPath); } } cleanup;

	if (!LoadRates("Telemetry=1\r\nAutoHitchReport=1\r\n")) return 2;
	Check(!g_cfg.telemetry && !g_cfg.autoHitchReport, "legacy defaults are not consent");
	if (!LoadRates("Telemetry=1junk\r\n", 23)) return 2;
	Check(!g_cfg.telemetry, "malformed opt-in");
	if (!LoadRates("Telemetry=1\r\n", 23)) return 2;
	Check(g_cfg.telemetry && g_cfg.autoHitchReport, "explicit D3D11 opt-in");
	if (!LoadRates("Telemetry=1\r\nNativeD3D9=1\r\n", 23)) return 2;
	SaveConfig();
	LoadConfig();
	Check(g_cfg.nativeD3D9 && !g_cfg.telemetry && !g_cfg.autoHitchReport, "native mode roundtrip");

	if (!LoadRates("MaxFps=1\r\nSimHz=31junk\r\nPedTick=299bad\r\n")) return 2;
	Check(GetMaxFps() == 0 && g_cfg.maxFps == 0, "invalid INI cap");
	Check(g_cfg.simHz == DetectDefaultSimHz() && g_cfg.pedTickHz == 100, "partial INI ticks");
	if (!LoadRates("MaxFps=-1\r\nSimHz=0\r\nCbugTicks=243\r\n", 20)) return 2;
	Check(GetMaxFps() == 0 && g_cfg.simHz == 0 && g_cfg.pedTickHz == 243, "legacy rate and negative cap");
	if (!LoadRates("MaxFps=10000\r\nSimHz=20\r\nPedTick=0\r\nCbugTicks=245\r\n")) return 2;
	Check(GetMaxFps() == 10000 && g_cfg.simHz == 20 && g_cfg.pedTickHz == 0, "explicit zero beats legacy");
	if (!LoadRates("PedTick=9999\r\nCbugTicks=245\r\n")) return 2;
	Check(g_cfg.pedTickHz == 100, "invalid PedTick revived stale legacy value");
	if (!LoadRates("MaxFps=42949672960\r\nSimHz=1001\r\nPedTick=19\r\n")) return 2;
	Check(GetMaxFps() == 0 && g_cfg.simHz == DetectDefaultSimHz() && g_cfg.pedTickHz == 100, "out of range");
	if (!LoadRates("MaxFps=120\r\nSimHz=100\r\nPedTick=100\r\n")) return 2;
	ui::hkCmdMc("fps 144 extra");
	ui::hkCmdMc("pedtick 60 extra");
	ui::hkCmdMc("tick 42 extra");
	LoadConfig();
	Check(GetMaxFps() == 120 && g_cfg.simHz == 100 && g_cfg.pedTickHz == 100, "command suffix persisted");
	SetMaxFps(120, true);
	sim::hkSampCmdFpsLimit("90 junk");
	Check(GetMaxFps() == 120, "fpslimit suffix");
	if (!LoadRates("MaxFps=120\r\nSimHz=100\r\nPedTick=100\r\n")) return 2;
	ui::hkCmdMc("fps +25");
	ui::hkCmdMc("tick -0");
	ui::hkCmdMc("cbug +20");
	Check(GetMaxFps() == 120 && g_cfg.simHz == 100 && g_cfg.pedTickHz == 100, "signed rate accepted");
	SetMaxFps(120, true);
	SetMaxFps(9, false);
	Check(GetMaxFps() == 120 && g_cfg.maxFps == 120, "setter below minimum");
	SetMaxFps(120, true);
	SetMaxFps(10001, true);
	LoadConfig();
	Check(GetMaxFps() == 120 && g_cfg.maxFps == 120, "setter above maximum");
	ui::hkCmdMc("fps 10  \t");
	ui::hkCmdMc("tick 1000");
	ui::hkCmdMc("cbug 0");
	LoadConfig();
	Check(GetMaxFps() == 10 && g_cfg.simHz == 1000 && g_cfg.pedTickHz == 0, "valid rates");
	sim::hkSampCmdFpsLimit("\t0 ");
	LoadConfig();
	Check(GetMaxFps() == 0, "unlimited");
	printf("settings_rates failures=%d\n", failures);
	return failures != 0;
}
