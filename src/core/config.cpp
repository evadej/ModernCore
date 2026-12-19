// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#include "config.h"

#include <atomic>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

namespace mc {

Config g_cfg{};

namespace {

char g_dir[MAX_PATH]      = {};
char g_modPath[MAX_PATH]  = {};
char g_iniPath[MAX_PATH]     = {};
char g_logPath[MAX_PATH]     = {};
char g_prevLogPath[MAX_PATH] = {};
char g_statePath[MAX_PATH]   = {};
char g_crashPath[MAX_PATH]   = {};
char g_pendingPath[MAX_PATH] = {};
std::atomic<uint32_t> g_maxFpsAtomic{ 0u };

uint32_t DetectDefaultSimHz()
{
	// Fixed 100 Hz simulation default (ideal GTA:SA physics & +C) paired with True-3D GPU Reprojection.
	return 100u;
}

void WriteIniUtf8(bool onlyIfMissing)
{
	if (g_iniPath[0] == '\0')
		return;
	if (onlyIfMissing && GetFileAttributesA(g_iniPath) != INVALID_FILE_ATTRIBUTES)
		return;
	HANDLE hf = CreateFileA(g_iniPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
	                        onlyIfMissing ? CREATE_NEW : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hf == INVALID_HANDLE_VALUE)
		return;

	static const uint8_t kUtf8Bom[3] = { 0xEF, 0xBB, 0xBF };
	char buf[8192]{};
	int n = 0;
	if (g_cfg.language != 0u) {
		n = _snprintf_s(
			buf, sizeof(buf), _TRUNCATE,
			"; ModernCore by Softik Inquisitor | tg: @softik_inquisitor (https://t.me/softik_inquisitor)\r\n"
			"; 1 = on, 0 = off. Most changes apply immediately; window/engine flags apply on restart.\r\n"
			"\r\n"
			"[ModernCore]\r\n"
			"; Master switch (0 = completely disable plugin, game runs on vanilla D3D9)\r\n"
			"Enabled=%u\r\n"
			"; Skip D3D11 and use native D3D9 + CPU/Sim/Input (restart required)\r\n"
			"NativeD3D9=%u\r\n"
			"\r\n"
			"; Present without VSync (DXGI Tearing), removes monitor refresh rate cap\r\n"
			"AllowTearing=%u\r\n"
			"\r\n"
			"; Dedicated D3D11 RenderThread so the game simulation thread never waits for the GPU\r\n"
			"AsyncPresent=%u\r\n"
			"\r\n"
			"; Force borderless fullscreen window instead of exclusive fullscreen\r\n"
			"Borderless=%u\r\n"
			"\r\n"
			"; True Exclusive Fullscreen (DXGI SetFullscreenState(TRUE), bypasses DWM Present ceiling; /mc fse)\r\n"
			"ExclusiveFullscreen=%u\r\n"
			"\r\n"
			"; Persistent glyph atlas cache - eliminates FPS drops on crowded markets, chat and 3D labels\r\n"
			"FontAtlas=%u\r\n"
			"\r\n"
			"; GPU-accelerated D3DX texture copies (market signs / dynamic text) without CPU stalls\r\n"
			"D3dxGpuCopy=%u\r\n"
			"\r\n"
			"; Coalesce 4000-8000 Hz mouse polling storms so they do not choke the game loop\r\n"
			"MouseMoveThrottle=%u\r\n"
			"\r\n"
			"; GPU Retained Mega-Draw for buildings, map geometry and static props\r\n"
			"RetainedStatic=%u\r\n"
			"\r\n"
			"; GPU Retained rendering for vehicles, multithreaded skinned peds and accessories\r\n"
			"RetainedDynamic=%u\r\n"
			"\r\n"
			"; GPU Retained rendering for world-space Im3D (water, shadows, particles, effects)\r\n"
			"RetainedIm3D=%u\r\n"
			"\r\n"
			"; Hardware Hi-Z occlusion culling skips hidden geometry behind walls and buildings\r\n"
			"HiZCulling=%u\r\n"
			"\r\n"
			"; Native D3D11 HBAO+ Ambient Occlusion (0 = off [default], 1 = medium, 2 = high / NVIDIA Inspector look)\r\n"
			"AmbientOcclusion=%u\r\n"
			"\r\n"
			"; D3D9 fixed-function fog on custom SM2.0 shaders (1 = on [default], restores smooth fogdist on Amazing & mods)\r\n"
			"ShaderFog=%u\r\n"
			"\r\n"
			"; Decoupled Sim/Render loop: game physics stays locked at SimHz (100 Hz) while GPU renders real 3D frames uncapped\r\n"
			"DecoupledTick=%u\r\n"
			"\r\n"
			"; Passive RawInput mouse observer for 0ms camera rotation and zero-loss +C clicks\r\n"
			"RawInput1000Hz=%u\r\n"
			"\r\n"
			"; True-3D GPU Reprojection: 0.0ms RawInput camera + GPU Sub-Tick motion for vehicles/peds (1 = on [default], 0 = 1:1 SimHz; /mc cam)\r\n"
			"CameraInterp=%u\r\n"
			"\r\n"
			"; GPU-instanced SA-MP 3D text labels & nametags + parallel LOS checks (Level L5)\r\n"
			"WorldTextGpu=%u\r\n"
			"\r\n"
			"; [CPU] RefPoolFix (up to -30%% frame time in crowds): dynamically grows GTA:SA's 3000-slot CReferences\r\n"
			"; pool and prunes stale refs incrementally instead of scanning every ped/vehicle/object on overflow\r\n"
			"RefPoolFix=%u\r\n"
			"\r\n"
			"; [CPU] StaticShadowCache (up to -60%% in custom mapping / Mine / Central Market): caches empty\r\n"
			"; CShadows::StoreStaticShadow results so GTA does not re-cast lights/pickups over thousands of triangles\r\n"
			"StaticShadowCache=%u\r\n"
			"\r\n"
			"; [CPU] OcclusionOff (-5-19%% in dense city): disables 2004 PS2 CPU software occlusion (COcclusion),\r\n"
			"; ModernCore already uses hardware Z-buffer and GPU Hi-Z occlusion culling\r\n"
			"OcclusionOff=%u\r\n"
			"\r\n"
			"; [CPU] MathSse2 (-15-20%% SimThread CPU): SSE2-accelerated GTA:SA triangle/box collision,\r\n"
			"; CMatrix vector/matrix math, CQuaternion::Slerp and RpHAnimIDGetIndex cache\r\n"
			"MathSse2=%u\r\n"
			"\r\n"
			"; [CPU] ArizonaCpuOpt (Arizona RP ONLY, auto-skipped on SA-MP / Amazing): replaces MinGW SJLJ\r\n"
			"; winpthreads spinlocks with lock-free TEB TLS + caches per-frame GetModuleHandleA/GetFileAttributesA\r\n"
			"ArizonaCpuOpt=%u\r\n"
			"\r\n"
			"; Show built-in ModernCore telemetry HUD on startup (first option inside F12 menu, or /mc hud)\r\n"
			"HudEnabled=%u\r\n"
			"\r\n"
			"; Settings menu hotkey: F12 default (F1-F24, INSERT, HOME, END, DELETE, PAUSE, A-Z, 0-9, 0x7B, or NONE)\r\n"
			"HudToggleKey=%s\r\n"
			"\r\n"
			"; Visual FPS cap (0 = unlimited, or 10-10000; changeable live via /mc fps or /fpslimit)\r\n"
			"MaxFps=%u\r\n"
			"\r\n"
			"; Simulation tick rate: 100 Hz default for ideal GTA physics (0 = 1:1 FPS, or 20-1000 Hz; SimHz > MaxFps enables Subtick)\r\n"
			"SimHz=%u\r\n"
			"\r\n"
			"; Local player physics tickrate (running, jumping, +C/shooting, driving): 100 default, 0 = off, or 20-1000 Hz (/mc pedtick 100)\r\n"
			"; Keeps your character & car responsive at PedTick Hz even when world SimHz is lower or CPU-bound\r\n"
			"PedTick=%u\r\n"
			"\r\n"
			"; FPS reported to SA-MP server via DrunkLevel (INI-only): 0 = SimHz (vanilla) [default], -1 = real RenderFPS (up to 250), 1-10000 = custom FPS\r\n"
			"ServerFps=%d\r\n"
			"\r\n"
			"; Write diagnostic log to ModernCore.log\r\n"
			"LogEnabled=%u\r\n"
			"\r\n"
			"; Telemetry & auto-diagnostics (0 = off by default, 1 = opt in on D3D11)\r\n"
			"; Sends ONLY performance metrics, FPS stats & crash logs to fix bugs faster.\r\n"
			"; No passwords, nicknames, tokens or personal data are ever collected or stored.\r\n"
			"Telemetry=%u\r\n"
			"\r\n"
			"; Language: 0 = Russian (default), 1 = English, 2 = Chinese\r\n"
			"Language=%u\r\n"
			"English=%u\r\n"
			"ConfigVersion=23\r\n",
			g_cfg.enabled ? 1u : 0u,
			g_cfg.nativeD3D9 ? 1u : 0u,
			g_cfg.allowTearing ? 1u : 0u,
			g_cfg.asyncPresent ? 1u : 0u,
			g_cfg.borderless ? 1u : 0u,
			g_cfg.exclusiveFullscreen ? 1u : 0u,
			g_cfg.fontAtlas ? 1u : 0u,
			g_cfg.d3dxGpuCopy ? 1u : 0u,
			g_cfg.mouseMoveThrottle ? 1u : 0u,
			g_cfg.retainedStatic ? 1u : 0u,
			g_cfg.retainedDynamic ? 1u : 0u,
			g_cfg.retainedIm3D ? 1u : 0u,
			g_cfg.hiZCulling ? 1u : 0u,
			g_cfg.ambientOcclusion,
			g_cfg.shaderFog ? 1u : 0u,
			g_cfg.decoupledTick ? 1u : 0u,
			g_cfg.rawInput1000Hz ? 1u : 0u,
			g_cfg.cameraInterp ? 1u : 0u,
			g_cfg.worldTextGpu ? 1u : 0u,
			g_cfg.refPoolFix ? 1u : 0u,
			g_cfg.staticShadowCache ? 1u : 0u,
			g_cfg.occlusionOff ? 1u : 0u,
			g_cfg.mathSse2 ? 1u : 0u,
			g_cfg.arizonaCpuOpt ? 1u : 0u,
			g_cfg.hudEnabled ? 1u : 0u,
			g_cfg.hudToggleKeyName,
			GetMaxFps(),
			g_cfg.simHz,
			g_cfg.pedTickHz,
			g_cfg.serverFps,
			g_cfg.logEnabled ? 1u : 0u,
			g_cfg.telemetry ? 1u : 0u,
			static_cast<unsigned>(g_cfg.language),
			g_cfg.english ? 1u : 0u);
	} else {
		n = _snprintf_s(
			buf, sizeof(buf), _TRUNCATE,
			"; ModernCore by Softik Inquisitor | tg: @softik_inquisitor (https://t.me/softik_inquisitor)\r\n"
			"; 1 = вкл, 0 = выкл. Изменения применяются сразу либо после перезапуска игры.\r\n"
			"\r\n"
			"[ModernCore]\r\n"
			"; Главный рубильник плагина (0 = полностью отключить, игра пойдёт на обычном D3D9)\r\n"
			"Enabled=%u\r\n"
			"; Пропустить D3D11 и использовать D3D9 + CPU/Sim/Input (после перезапуска)\r\n"
			"NativeD3D9=%u\r\n"
			"\r\n"
			"; Вывод без вертикальной синхронизации (DXGI Tearing), убирает лок FPS под герцовку монитора\r\n"
			"AllowTearing=%u\r\n"
			"\r\n"
			"; Отдельный поток рендера D3D11, чтобы главный поток игры не ждал видеокарту\r\n"
			"AsyncPresent=%u\r\n"
			"\r\n"
			"; Принудительное окно без рамок вместо обычного полноэкранного режима\r\n"
			"Borderless=%u\r\n"
			"\r\n"
			"; Настоящий Exclusive Fullscreen (DXGI SetFullscreenState(TRUE), обходит потолок DWM Present; /mc fse)\r\n"
			"ExclusiveFullscreen=%u\r\n"
			"\r\n"
			"; Кеш шрифтов (атлас глифов) - убирает просадки FPS от кучи ников, чата и 3D текстов на ЦР\r\n"
			"FontAtlas=%u\r\n"
			"\r\n"
			"; Копирование текстур D3DX (текст на лавках и объектах) силами видеокарты без фризов\r\n"
			"D3dxGpuCopy=%u\r\n"
			"\r\n"
			"; Сглаживание шторма мышек на 4000-8000 Гц, чтобы они не вешали поток игры\r\n"
			"MouseMoveThrottle=%u\r\n"
			"\r\n"
			"; GPU-рендер карты, зданий и статичных объектов (лавок ЦР, пропов) через единые буферы\r\n"
			"RetainedStatic=%u\r\n"
			"\r\n"
			"; GPU-рендер машин, скинов игроков (многопоточный скиннинг) и аксессуаров\r\n"
			"RetainedDynamic=%u\r\n"
			"\r\n"
			"; GPU-рендер воды, теней, частиц, неба и эффектов в мировых координатах\r\n"
			"RetainedIm3D=%u\r\n"
			"\r\n"
			"; Отсечение невидимых объектов за стенами и зданиями силами видеокарты (Hi-Z)\r\n"
			"HiZCulling=%u\r\n"
			"\r\n"
			"; Встроенный D3D11 HBAO+ Ambient Occlusion (0 = выкл [по умолчанию], 1 = средний, 2 = высокий как NVIDIA AO)\r\n"
			"AmbientOcclusion=%u\r\n"
			"\r\n"
			"; Мягкий D3D9-туман (fogdist) на кастомных SM2.0 шейдерах зданий/модов (1 = вкл [по умолчанию], 0 = выкл)\r\n"
			"ShaderFog=%u\r\n"
			"\r\n"
			"; Разделение физики и рендера: физика игры идёт ровно на 100 Гц, а GPU честно рисует 3D-кадры без потолка\r\n"
			"DecoupledTick=%u\r\n"
			"\r\n"
			"; Пассивный RawInput (1000-8000 Гц): мгновенный отклик камеры и защита коротких кликов для +C\r\n"
			"RawInput1000Hz=%u\r\n"
			"\r\n"
			"; Честная GPU-перерисовка 3D: 0.0ms RawInput камера + плавное движение машин и педов (1 = вкл [по умолчанию], 0 = 1:1 SimHz; /mc cam)\r\n"
			"CameraInterp=%u\r\n"
			"\r\n"
			"; GPU-репроекция 3D-текстов и ников SA-MP на 1000+ Гц + многопоточный LOS (уровень L5)\r\n"
			"WorldTextGpu=%u\r\n"
			"\r\n"
			"; [CPU] RefPoolFix (до -30%% времени кадра в толпе): расширяет пул ссылок GTA:SA (3000 мест) и чистит\r\n"
			"; устаревшие ссылки плавно по кадрам вместо полного перебора всех педов, машин и объектов при переполнении\r\n"
			"RefPoolFix=%u\r\n"
			"\r\n"
			"; [CPU] StaticShadowCache (до -60%% в маппинге / на Шахте / ЦР): кеширует пустые проекции статических\r\n"
			"; теней (CShadows::StoreStaticShadow), чтобы игра не гоняла лампы и пикапы по коллизии каждый кадр\r\n"
			"StaticShadowCache=%u\r\n"
			"\r\n"
			"; [CPU] OcclusionOff (-5-19%% кадра в городе): отключает старую PS2 софт-окклюзию 2004 года на CPU\r\n"
			"; (COcclusion), т.к. ModernCore использует аппаратный Z-буфер и GPU Hi-Z отсечение\r\n"
			"OcclusionOff=%u\r\n"
			"\r\n"
			"; [CPU] MathSse2 (-15-20%% нагрузки CPU в симуляции): переносит коллизии треугольников/боксов,\r\n"
			"; математику CMatrix, CQuaternion::Slerp и кеш RpHAnimIDGetIndex с x87 на SSE2\r\n"
			"MathSse2=%u\r\n"
			"\r\n"
			"; [CPU] ArizonaCpuOpt (ТОЛЬКО для Arizona RP, на SA-MP / Amazing не включается): убирает спинлоки\r\n"
			"; MinGW SJLJ (vorbisFile/crashlog/AZVoice) + кеширует ежекадровые GetModuleHandleA и GetFileAttributesA\r\n"
			"ArizonaCpuOpt=%u\r\n"
			"\r\n"
			"; Встроенный HUD телеметрии ModernCore при запуске (первая настройка в меню F12 или /mc hud)\r\n"
			"HudEnabled=%u\r\n"
			"\r\n"
			"; Клавиша меню настроек: по умолчанию F12 (F1-F24, INSERT, HOME, END, DELETE, PAUSE, A-Z, 0-9, 0x7B, либо NONE)\r\n"
			"HudToggleKey=%s\r\n"
			"\r\n"
			"; Лимит FPS на рендер (0 = без лимита, либо любое число 10-10000; меняется прямо в игре через /mc fps)\r\n"
			"MaxFps=%u\r\n"
			"\r\n"
			"; Частота логики и физики игры: по умолчанию 100 Гц (0 = 1:1 FPS, либо 20-1000 Гц; при SimHz > MaxFps работает сабтик)\r\n"
			"SimHz=%u\r\n"
			"\r\n"
			"; Частота физики твоего персонажа и машины (бег, прыжки, +C/стрельба, езда): 100 по умолчанию, 0 = выкл, либо 20-1000 Гц (/mc pedtick 100)\r\n"
			"; Держит твоего персонажа и авто на PedTick Гц даже если мир просел или стоит низкий SimHz\r\n"
			"PedTick=%u\r\n"
			"\r\n"
			"; FPS, отправляемый на сервер SA-MP через DrunkLevel (только в INI): 0 = по тику SimHz [по умолчанию], -1 = реальный RenderFPS (до 250), 1-10000 = свой FPS\r\n"
			"ServerFps=%d\r\n"
			"\r\n"
			"; Писать подробный лог работы в ModernCore.log\r\n"
			"LogEnabled=%u\r\n"
			"\r\n"
			"; Телеметрия и автодиагностика (0 = выкл по умолчанию, 1 = разрешить на D3D11)\r\n"
			"; На сервер уходят исключительно логи производительности, FPS и краши, чтобы быстрее чинить баги.\r\n"
			"; Никакие пароли, ники, токены и личные данные не собираются и не хранятся.\r\n"
			"Telemetry=%u\r\n"
			"\r\n"
			"; Язык интерфейса: 0 = Русский (по умолчанию), 1 = English, 2 = 中文\r\n"
			"Language=%u\r\n"
			"English=%u\r\n"
			"ConfigVersion=23\r\n",
			g_cfg.enabled ? 1u : 0u,
			g_cfg.nativeD3D9 ? 1u : 0u,
			g_cfg.allowTearing ? 1u : 0u,
			g_cfg.asyncPresent ? 1u : 0u,
			g_cfg.borderless ? 1u : 0u,
			g_cfg.exclusiveFullscreen ? 1u : 0u,
			g_cfg.fontAtlas ? 1u : 0u,
			g_cfg.d3dxGpuCopy ? 1u : 0u,
			g_cfg.mouseMoveThrottle ? 1u : 0u,
			g_cfg.retainedStatic ? 1u : 0u,
			g_cfg.retainedDynamic ? 1u : 0u,
			g_cfg.retainedIm3D ? 1u : 0u,
			g_cfg.hiZCulling ? 1u : 0u,
			g_cfg.ambientOcclusion,
			g_cfg.shaderFog ? 1u : 0u,
			g_cfg.decoupledTick ? 1u : 0u,
			g_cfg.rawInput1000Hz ? 1u : 0u,
			g_cfg.cameraInterp ? 1u : 0u,
			g_cfg.worldTextGpu ? 1u : 0u,
			g_cfg.refPoolFix ? 1u : 0u,
			g_cfg.staticShadowCache ? 1u : 0u,
			g_cfg.occlusionOff ? 1u : 0u,
			g_cfg.mathSse2 ? 1u : 0u,
			g_cfg.arizonaCpuOpt ? 1u : 0u,
			g_cfg.hudEnabled ? 1u : 0u,
			g_cfg.hudToggleKeyName,
			GetMaxFps(),
			g_cfg.simHz,
			g_cfg.pedTickHz,
			g_cfg.serverFps,
			g_cfg.logEnabled ? 1u : 0u,
			g_cfg.telemetry ? 1u : 0u,
			static_cast<unsigned>(g_cfg.language),
			g_cfg.english ? 1u : 0u);
	}
	if (n > 0 && g_cfg.autoDumpFrame > 0u && static_cast<size_t>(n) + 32u < sizeof(buf)) {
		const int extra = _snprintf_s(buf + n, sizeof(buf) - static_cast<size_t>(n), _TRUNCATE,
		                              "\r\nAutoDumpFrame=%u\r\n", g_cfg.autoDumpFrame);
		if (extra > 0) n += extra;
	}

	DWORD written = 0;
	WriteFile(hf, kUtf8Bom, sizeof(kUtf8Bom), &written, nullptr);
	if (n > 0)
		WriteFile(hf, buf, static_cast<DWORD>(n), &written, nullptr);
	CloseHandle(hf);
}

bool IniNeedsRewrite(bool wantEnglish)
{
	HANDLE hf = CreateFileA(g_iniPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
	                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hf == INVALID_HANDLE_VALUE)
		return false;
	char head[640]{};
	DWORD rd = 0;
	const BOOL ok = ReadFile(hf, head, sizeof(head) - 1u, &rd, nullptr);
	CloseHandle(hf);
	if (!ok || rd == 0) return false;
	if (strstr(head, "???") != nullptr) return true;
	const bool hasEnMarker = (strstr(head, "Master switch") != nullptr);
	const bool hasRuMarker = (strstr(head, "рубильник") != nullptr);
	if (wantEnglish && !hasEnMarker) return true;
	if (!wantEnglish && !hasRuMarker) return true;
	return false;
}

} // namespace

void InitPaths(void *hModule)
{
	GetModuleFileNameA(static_cast<HMODULE>(hModule), g_modPath, MAX_PATH);
	strcpy_s(g_dir, sizeof(g_dir), g_modPath);
	if (char *slash = strrchr(g_dir, '\\'))
		*slash = '\0';

	_snprintf_s(g_iniPath,   sizeof(g_iniPath),   _TRUNCATE, "%s\\ModernCore.ini", g_dir);
	_snprintf_s(g_logPath,   sizeof(g_logPath),   _TRUNCATE, "%s\\ModernCore.log", g_dir);
	_snprintf_s(g_crashPath, sizeof(g_crashPath), _TRUNCATE, "%s\\ModernCore.log", g_dir);

	// Keep transient state, previous-session log snapshot, and crash marker strictly in %TEMP%
	// (keyed by game folder hash so multiple GTA installs never collide, and game folder stays clean).
	uint32_t dirHash = 2166136261u;
	for (const char *p = g_dir; *p; ++p) {
		dirHash ^= static_cast<uint8_t>(tolower(static_cast<unsigned char>(*p)));
		dirHash *= 16777619u;
	}
	char tmpDir[MAX_PATH] = {};
	if (GetTempPathA(sizeof(tmpDir), tmpDir) > 0) {
		_snprintf_s(g_statePath,   sizeof(g_statePath),   _TRUNCATE, "%sModernCore_%08X.state",         tmpDir, dirHash);
		_snprintf_s(g_prevLogPath, sizeof(g_prevLogPath), _TRUNCATE, "%sModernCore_%08X_prev.log",      tmpDir, dirHash);
		_snprintf_s(g_pendingPath, sizeof(g_pendingPath), _TRUNCATE, "%sModernCore_%08X_crash.pending", tmpDir, dirHash);
	} else {
		_snprintf_s(g_statePath,   sizeof(g_statePath),   _TRUNCATE, "%s\\ModernCore.state",         g_dir);
		_snprintf_s(g_prevLogPath, sizeof(g_prevLogPath), _TRUNCATE, "%s\\ModernCore_prev.log",      g_dir);
		_snprintf_s(g_pendingPath, sizeof(g_pendingPath), _TRUNCATE, "%s\\ModernCore_crash.pending", g_dir);
	}
}

static void CleanLegacyDiagnostics()
{
	if (g_dir[0] != '\0') {
		char oldFile[MAX_PATH] = {};
		_snprintf_s(oldFile, sizeof(oldFile), _TRUNCATE, "%s\\ModernCore.state", g_dir);
		if (_stricmp(oldFile, g_statePath) != 0) DeleteFileA(oldFile);
		_snprintf_s(oldFile, sizeof(oldFile), _TRUNCATE, "%s\\ModernCore_prev.log", g_dir);
		if (_stricmp(oldFile, g_prevLogPath) != 0) DeleteFileA(oldFile);
	}
}

const char *PluginDir()        { return g_dir; }
const char *PluginModulePath() { return g_modPath; }
const char *IniPath()          { return g_iniPath; }
const char *LogPath()          { return g_logPath; }
const char *PrevLogPath()      { return g_prevLogPath; }
const char *StatePath()        { return g_statePath; }
const char *CrashLogPath()     { return g_crashPath; }
const char *PendingCrashPath() { return g_pendingPath; }

bool ParseRate(const char *text, unsigned long minimum, unsigned long maximum, unsigned long &out)
{
	if (!text) return false;
	while (*text == ' ' || *text == '\t') ++text;
	if (*text < '0' || *text > '9') return false;
	char *end = nullptr;
	const unsigned long value = strtoul(text, &end, 10);
	while (*end == ' ' || *end == '\t') ++end;
	if (*end || (value && (value < minimum || value > maximum))) return false;
	out = value;
	return true;
}

void LoadConfig()
{
	auto getBool = [](const char *k, int def) {
		return GetPrivateProfileIntA("ModernCore", k, def, g_iniPath) != 0;
	};
	g_cfg.enabled = getBool("Enabled", 1);
	if (!g_cfg.enabled) return;

	CleanLegacyDiagnostics();
	const uint32_t defaultSimHz = DetectDefaultSimHz();
	g_cfg.simHz = defaultSimHz;
	WriteIniUtf8(true);
	g_cfg.allowTearing      = getBool("AllowTearing", 1);
	g_cfg.asyncPresent      = getBool("AsyncPresent", 1);
	g_cfg.borderless        = getBool("Borderless", 0);
	g_cfg.exclusiveFullscreen = getBool("ExclusiveFullscreen", 0);
	g_cfg.fontAtlas         = getBool("FontAtlas", 1);
	g_cfg.d3dxGpuCopy       = getBool("D3dxGpuCopy", 1);
	g_cfg.mouseMoveThrottle = getBool("MouseMoveThrottle", 1);
	g_cfg.retainedStatic    = getBool("RetainedStatic", 1);
	g_cfg.retainedDynamic   = getBool("RetainedDynamic", 1);
	g_cfg.retainedIm3D      = getBool("RetainedIm3D", 1);
	g_cfg.hiZCulling        = getBool("HiZCulling", 1);
	g_cfg.ambientOcclusion  = static_cast<uint32_t>(GetPrivateProfileIntA("ModernCore", "AmbientOcclusion", 0, g_iniPath));
	if (g_cfg.ambientOcclusion > 2u) g_cfg.ambientOcclusion = 2u;
	g_cfg.shaderFog         = getBool("ShaderFog", 1);
	g_cfg.decoupledTick     = getBool("DecoupledTick", 1);
	g_cfg.rawInput1000Hz    = getBool("RawInput1000Hz", 1);
	g_cfg.cameraInterp      = getBool("CameraInterp", 1);
	g_cfg.worldTextGpu      = getBool("WorldTextGpu", 1);
	g_cfg.refPoolFix        = getBool("RefPoolFix", 1);
	g_cfg.staticShadowCache = getBool("StaticShadowCache", 1);
	g_cfg.occlusionOff      = getBool("OcclusionOff", 1);
	g_cfg.mathSse2          = getBool("MathSse2", 1);
	g_cfg.arizonaCpuOpt     = getBool("ArizonaCpuOpt", 1);
	g_cfg.hudEnabled        = getBool("HudEnabled", 1);
	{
		char keyBuf[32]{};
		GetPrivateProfileStringA("ModernCore", "HudToggleKey", "F12", keyBuf, sizeof(keyBuf), g_iniPath);
		g_cfg.hudToggleVk = ParseKeyNameToVk(keyBuf);
		FormatVkName(g_cfg.hudToggleVk, g_cfg.hudToggleKeyName, sizeof(g_cfg.hudToggleKeyName));
	}
	auto readRate = [](const char *name, uint32_t minimum, uint32_t maximum, uint32_t fallback,
	                   uint32_t missing = UINT32_MAX) -> uint32_t {
		char text[32]{};
		unsigned long value = 0;
		const DWORD n = GetPrivateProfileStringA("ModernCore", name, "", text, sizeof(text), g_iniPath);
		if (!n && missing != UINT32_MAX) return missing;
		return n < sizeof(text) - 1 && ParseRate(text, minimum, maximum, value) ? value : fallback;
	};
	g_cfg.maxFps = readRate("MaxFps", 10, 10000, 0);
	g_cfg.simHz = readRate("SimHz", 20, 1000, defaultSimHz);
	const uint32_t legacyTick = readRate("CbugTicks", 20, 1000, 100);
	g_cfg.pedTickHz = readRate("PedTick", 20, 1000, 100, legacyTick ? legacyTick : 100u);
	{
		char sfBuf[32]{};
		GetPrivateProfileStringA("ModernCore", "ServerFps", "0", sfBuf, sizeof(sfBuf), g_iniPath);
		long sfVal = strtol(sfBuf, nullptr, 10);
		if (sfVal < -1L) sfVal = -1L;
		if (sfVal > 10000L) sfVal = 10000L;
		g_cfg.serverFps = static_cast<int32_t>(sfVal);
	}
	g_cfg.autoDumpFrame     = static_cast<uint32_t>(GetPrivateProfileIntA("ModernCore", "AutoDumpFrame", 0, g_iniPath));
	g_cfg.logEnabled        = getBool("LogEnabled", 1);
	g_cfg.nativeD3D9 = getBool("NativeD3D9", 0);
	// Previous versions wrote Telemetry=1 automatically, even on the first launch.
	const uint32_t cfgVer = GetPrivateProfileIntA("ModernCore", "ConfigVersion", 1, g_iniPath);
	char consent[8]{};
	GetPrivateProfileStringA("ModernCore", "Telemetry", "", consent, sizeof(consent), g_iniPath);
	g_cfg.telemetry = !g_cfg.nativeD3D9 && cfgVer >= 23u && strcmp(consent, "1") == 0;
	g_cfg.autoHitchReport   = g_cfg.telemetry;
	g_cfg.english           = getBool("English", 0);
	{
		const int langVal = GetPrivateProfileIntA("ModernCore", "Language", -1, g_iniPath);
		if (langVal >= 0 && langVal <= 2) {
			g_cfg.language = static_cast<uint8_t>(langVal);
			g_cfg.english  = (g_cfg.language == 1u);
		} else {
			g_cfg.language = g_cfg.english ? 1u : 0u;
		}
	}

	bool migrated = cfgVer < 23u;
	if (cfgVer < 3u) {
		if (g_cfg.simHz == 0u)
			g_cfg.simHz = defaultSimHz;
		migrated = true;
	}
	if (cfgVer < 7u) {
		// Restore core engine killer features in case a user accidentally toggled them off in older F11 menus.
		g_cfg.allowTearing    = true;
		g_cfg.hiZCulling      = true;
		g_cfg.decoupledTick   = true;
		g_cfg.worldTextGpu    = true;
		g_cfg.retainedStatic  = true;
		g_cfg.retainedDynamic = true;
		g_cfg.retainedIm3D    = true;
		migrated = true;
	}
	if (cfgVer < 8u) {
		// Upgrade default 100 Hz users on >100 Hz monitors to native monitor refresh rate.
		if (g_cfg.simHz == 100u && defaultSimHz > 100u)
			g_cfg.simHz = defaultSimHz;
		migrated = true;
	}
	if (cfgVer < 9u) {
		// Rebind HUD toggle key to F12 and write HudToggleKey into INI.
		migrated = true;
	}
	if (cfgVer < 13u) {
		// Enable True-3D GPU Reprojection (0ms RawInput Camera + GPU Sub-Tick Motion, zero CopyResource duplicates)
		// with ideal 100 Hz simulation default.
		g_cfg.cameraInterp = true;
		migrated = true;
	}
	if (cfgVer < 15u) {
		migrated = true;
	}
	if (cfgVer < 18u) {
		// Default ServerFps to 0 (vanilla SimHz); user can override to -1 (real RenderFPS <=250) or 1..10000 in INI.
		g_cfg.serverFps = 0;
		migrated = true;
	}
	if (cfgVer < 21u) {
		// CbugTicks was read above when PedTick was absent.
		migrated = true;
	}
	if (cfgVer < 22u) {
		// Remove ForcedLevel from user INI (engine tier is managed automatically by Boot Sentinel).
		migrated = true;
	}

	g_maxFpsAtomic.store(g_cfg.maxFps, std::memory_order_relaxed);

	// Auto-repair INI files whose comments are corrupted, need schema migration, or need RU<->EN rewrite.
	if (migrated || IniNeedsRewrite(g_cfg.language != 0u))
		WriteIniUtf8(false);
}

uint32_t GetMaxFps()
{
	return g_maxFpsAtomic.load(std::memory_order_relaxed);
}

void SetMaxFps(uint32_t fps, bool persistToIni)
{
	if (fps && (fps < 10u || fps > 10000u)) return;
	g_cfg.maxFps = fps;
	g_maxFpsAtomic.store(fps, std::memory_order_relaxed);
	if (persistToIni)
		WriteIniUtf8(false);
}

void SaveConfig()
{
	WriteIniUtf8(false);
}

void ResetConfigDefaults()
{
	const bool prevLog = g_cfg.logEnabled;
	g_cfg = Config{};
	g_cfg.simHz = DetectDefaultSimHz();
	g_cfg.logEnabled = prevLog;
	g_maxFpsAtomic.store(g_cfg.maxFps, std::memory_order_relaxed);
	SaveConfig();
}

uint32_t ParseKeyNameToVk(const char *str)
{
	if (!str) return VK_F12;
	while (*str == ' ' || *str == '\t') ++str;
	char buf[32]{};
	size_t len = 0;
	while (str[len] && str[len] != ' ' && str[len] != '\t' && str[len] != '\r' && str[len] != '\n' && len + 1 < sizeof(buf)) {
		buf[len] = static_cast<char>(toupper(static_cast<unsigned char>(str[len])));
		++len;
	}
	buf[len] = '\0';
	if (len == 0) return VK_F12;
	if (strcmp(buf, "NONE") == 0 || strcmp(buf, "OFF") == 0 || strcmp(buf, "0") == 0) return 0u;
	if (buf[0] == 'F' && len >= 2 && isdigit(static_cast<unsigned char>(buf[1]))) {
		const unsigned long n = strtoul(buf + 1, nullptr, 10);
		if (n >= 1u && n <= 24u) return static_cast<uint32_t>(VK_F1 + (n - 1u));
	}
	if (len == 1 && ((buf[0] >= 'A' && buf[0] <= 'Z') || (buf[0] >= '0' && buf[0] <= '9')))
		return static_cast<uint32_t>(static_cast<unsigned char>(buf[0]));
	static constexpr struct { const char *name; uint32_t vk; } kMap[] = {
		{ "INSERT", VK_INSERT }, { "INS", VK_INSERT },
		{ "DELETE", VK_DELETE }, { "DEL", VK_DELETE },
		{ "HOME", VK_HOME }, { "END", VK_END },
		{ "PAGEUP", VK_PRIOR }, { "PGUP", VK_PRIOR },
		{ "PAGEDOWN", VK_NEXT }, { "PGDN", VK_NEXT },
		{ "PAUSE", VK_PAUSE }, { "SCROLL", VK_SCROLL }, { "SCRLK", VK_SCROLL },
		{ "TAB", VK_TAB }, { "CAPS", VK_CAPITAL }, { "SPACE", VK_SPACE },
		{ "TILDE", VK_OEM_3 }, { "~", VK_OEM_3 }, { "`", VK_OEM_3 },
		{ "MINUS", VK_OEM_MINUS }, { "-", VK_OEM_MINUS },
		{ "PLUS", VK_OEM_PLUS }, { "=", VK_OEM_PLUS },
		{ "NUM0", VK_NUMPAD0 }, { "NUM1", VK_NUMPAD1 }, { "NUM2", VK_NUMPAD2 },
		{ "NUM3", VK_NUMPAD3 }, { "NUM4", VK_NUMPAD4 }, { "NUM5", VK_NUMPAD5 },
		{ "NUM6", VK_NUMPAD6 }, { "NUM7", VK_NUMPAD7 }, { "NUM8", VK_NUMPAD8 },
		{ "NUM9", VK_NUMPAD9 }, { "NUM*", VK_MULTIPLY }, { "NUM+", VK_ADD },
		{ "NUM-", VK_SUBTRACT }, { "NUM.", VK_DECIMAL }, { "NUM/", VK_DIVIDE },
	};
	for (const auto &e : kMap) {
		if (strcmp(buf, e.name) == 0) return e.vk;
	}
	char *endp = nullptr;
	const unsigned long v = strtoul(buf, &endp, 0);
	if (endp && *endp == '\0' && v >= 1u && v <= 254u)
		return static_cast<uint32_t>(v);
	return VK_F12;
}

void FormatVkName(uint32_t vk, char *out, size_t cap)
{
	if (!out || cap == 0) return;
	if (vk == 0u) { _snprintf_s(out, cap, _TRUNCATE, "NONE"); return; }
	if (vk >= VK_F1 && vk <= VK_F24) {
		_snprintf_s(out, cap, _TRUNCATE, "F%u", static_cast<unsigned>(vk - VK_F1 + 1u));
		return;
	}
	if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
		_snprintf_s(out, cap, _TRUNCATE, "%c", static_cast<char>(vk));
		return;
	}
	if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
		_snprintf_s(out, cap, _TRUNCATE, "NUM%u", static_cast<unsigned>(vk - VK_NUMPAD0));
		return;
	}
	const char *n = nullptr;
	switch (vk) {
	case VK_INSERT:   n = "INS"; break;
	case VK_DELETE:   n = "DEL"; break;
	case VK_HOME:     n = "HOME"; break;
	case VK_END:      n = "END"; break;
	case VK_PRIOR:    n = "PGUP"; break;
	case VK_NEXT:     n = "PGDN"; break;
	case VK_PAUSE:    n = "PAUSE"; break;
	case VK_SCROLL:   n = "SCRLK"; break;
	case VK_TAB:      n = "TAB"; break;
	case VK_CAPITAL:  n = "CAPS"; break;
	case VK_SPACE:    n = "SPACE"; break;
	case VK_OEM_3:    n = "TILDE"; break;
	case VK_OEM_MINUS:n = "MINUS"; break;
	case VK_OEM_PLUS: n = "PLUS"; break;
	case VK_MULTIPLY: n = "NUM*"; break;
	case VK_ADD:      n = "NUM+"; break;
	case VK_SUBTRACT: n = "NUM-"; break;
	case VK_DECIMAL:  n = "NUM."; break;
	case VK_DIVIDE:   n = "NUM/"; break;
	default: break;
	}
	if (n) _snprintf_s(out, cap, _TRUNCATE, "%s", n);
	else   _snprintf_s(out, cap, _TRUNCATE, "0x%02X", static_cast<unsigned>(vk));
}

} // namespace mc
