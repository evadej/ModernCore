// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
#include "log.h"
#include "stall_progress.h"
#include "config.h"
#include "issue_reporter.h"
#include "patch.h"

#include <atomic>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

namespace mc {

namespace {

struct RingEntry {
	uint32_t       tickMs;
	uint32_t       tid;
	LifecycleEvent ev;
	uint32_t       d0;
	uint32_t       d1;
};

constexpr uint32_t kRingCap = 64u;
RingEntry              g_ring[kRingCap] = {};
std::atomic<uint32_t>  g_ringHead{0}; // [Atomic: Any->CrashObserver]

SRWLOCK g_logLock = SRWLOCK_INIT; // Lock order #3 (leaf lock)
HANDLE  g_logFile = INVALID_HANDLE_VALUE;
DWORD   g_startMs = 0;

const char *EventName(LifecycleEvent ev)
{
	switch (ev) {
	case LifecycleEvent::Boot:         return "Boot";
	case LifecycleEvent::CreateDevice: return "CreateDevice";
	case LifecycleEvent::Reset:        return "Reset";
	case LifecycleEvent::PresentFirst: return "PresentFirst";
	case LifecycleEvent::AltTabOut:    return "AltTabOut";
	case LifecycleEvent::AltTabIn:     return "AltTabIn";
	case LifecycleEvent::Resize:       return "Resize";
	case LifecycleEvent::TdrRecovered: return "TdrRecovered";
	case LifecycleEvent::Degrade:      return "Degrade";
	case LifecycleEvent::HookFault:    return "HookFault";
	case LifecycleEvent::VaTrim:       return "VaTrim";
	case LifecycleEvent::F8Readback:   return "F8Readback";
	case LifecycleEvent::Shutdown:     return "Shutdown";
	default:                           return "?";
	}
}

void WriteLine(const char *level, const char *fmt, va_list args)
{
	if (!g_cfg.logEnabled)
		return;
	char msg[1024];
	_vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, args);

	SYSTEMTIME st{};
	GetLocalTime(&st);
	char line[1200];
	const int n = _snprintf_s(line, sizeof(line), _TRUNCATE,
	                          "[%02u:%02u:%02u.%03u] [%s] [T:%lu] %s\r\n",
	                          st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
	                          level, static_cast<unsigned long>(GetCurrentThreadId()), msg);
	if (n <= 0)
		return;

	AcquireSRWLockExclusive(&g_logLock);
	if (g_logFile != INVALID_HANDLE_VALUE) {
		DWORD written = 0;
		WriteFile(g_logFile, line, static_cast<DWORD>(n), &written, nullptr);
		if (level[0] == 'E')
			FlushFileBuffers(g_logFile);
	}
	ReleaseSRWLockExclusive(&g_logLock);
}

void AppendModForAddr(char *buf, size_t cap, uintptr_t addr)
{
	HMODULE hm = nullptr;
	if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
	                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                        reinterpret_cast<LPCSTR>(addr), &hm) || !hm) {
		_snprintf_s(buf, cap, _TRUNCATE, "0x%08X (?)", static_cast<unsigned>(addr));
		return;
	}
	char mod[MAX_PATH] = {};
	GetModuleFileNameA(hm, mod, MAX_PATH);
	const char *base = strrchr(mod, '\\');
	base = base ? base + 1 : mod;
	_snprintf_s(buf, cap, _TRUNCATE, "0x%08X (%s+0x%X)",
	            static_cast<unsigned>(addr), base,
	            static_cast<unsigned>(addr - reinterpret_cast<uintptr_t>(hm)));
}

bool IsReadableMem(uintptr_t addr, size_t bytes)
{
	if (addr < 0x10000u) return false;
	MEMORY_BASIC_INFORMATION mbi{};
	if (VirtualQuery(reinterpret_cast<const void *>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
		return false;
	if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
		return false;
	const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
	return addr + bytes <= end;
}

bool IsExecCodeAddr(uintptr_t addr)
{
	if (addr < 0x10000u) return false;
	MEMORY_BASIC_INFORMATION mbi{};
	if (VirtualQuery(reinterpret_cast<const void *>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
		return false;
	if (mbi.State != MEM_COMMIT) return false;
	const DWORD p = mbi.Protect & 0xFFu;
	return p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ ||
	       p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
}

struct CrashFiles {
	HANDLE log;
	HANDLE pending = INVALID_HANDLE_VALUE;
};

void WriteCrashStr(CrashFiles files, const char *s, int len)
{
	if (len > 0) {
		DWORD w = 0;
		WriteFile(files.log, s, static_cast<DWORD>(len), &w, nullptr);
		if (files.pending != INVALID_HANDLE_VALUE)
			WriteFile(files.pending, s, static_cast<DWORD>(len), &w, nullptr);
	}
}

void WriteContextStackTrace(CrashFiles hf, const CONTEXT &c)
{
	char line[384];
	char loc[320];
	const int hdrLen = _snprintf_s(line, sizeof(line), _TRUNCATE,
	                               "Regs: EAX=0x%08X EBX=0x%08X ECX=0x%08X EDX=0x%08X ESI=0x%08X EDI=0x%08X EBP=0x%08X ESP=0x%08X EFlags=0x%08X\r\n"
	                               "StackTrace (EBP walk):\r\n",
	                               static_cast<unsigned>(c.Eax), static_cast<unsigned>(c.Ebx),
	                               static_cast<unsigned>(c.Ecx), static_cast<unsigned>(c.Edx),
	                               static_cast<unsigned>(c.Esi), static_cast<unsigned>(c.Edi),
	                               static_cast<unsigned>(c.Ebp), static_cast<unsigned>(c.Esp),
	                               static_cast<unsigned>(c.EFlags));
	WriteCrashStr(hf, line, hdrLen);

	uintptr_t ebp = c.Ebp;
	uintptr_t prevRet = 0;
	uint32_t  repeatCnt = 0;
	int       printed = 0;
	for (int step = 0; step < 512 && printed < 24; ++step) {
		if (!IsReadableMem(ebp, 8u)) break;
		const uintptr_t nextEbp = *reinterpret_cast<const uintptr_t *>(ebp);
		const uintptr_t retAddr = *reinterpret_cast<const uintptr_t *>(ebp + 4u);
		if (!IsExecCodeAddr(retAddr)) break;
		if (retAddr == prevRet) {
			++repeatCnt;
		} else {
			if (repeatCnt > 0) {
				WriteCrashStr(hf, line, _snprintf_s(line, sizeof(line), _TRUNCATE,
				                                    "    ... (repeated %ux)\r\n", repeatCnt));
				repeatCnt = 0;
			}
			AppendModForAddr(loc, sizeof(loc), retAddr);
			WriteCrashStr(hf, line, _snprintf_s(line, sizeof(line), _TRUNCATE,
			                                    "  #%02d %s\r\n", printed, loc));
			prevRet = retAddr;
			++printed;
		}
		if (nextEbp <= ebp || (nextEbp - ebp) > 0x100000u) break;
		ebp = nextEbp;
	}
	if (repeatCnt > 0) {
		WriteCrashStr(hf, line, _snprintf_s(line, sizeof(line), _TRUNCATE,
		                                    "    ... (repeated %ux)\r\n", repeatCnt));
	}

	static const char kScanHdr[] = "StackScan (raw ESP return candidates):\r\n";
	WriteCrashStr(hf, kScanHdr, static_cast<int>(sizeof(kScanHdr) - 1u));
	uintptr_t esp = c.Esp & ~3u;
	uintptr_t prevScan = 0;
	uint32_t  scanRep = 0;
	int       scanPrinted = 0;
	for (int i = 0; i < 512 && scanPrinted < 20; ++i) {
		const uintptr_t slot = esp + static_cast<uintptr_t>(i) * 4u;
		if (!IsReadableMem(slot, 4u)) break;
		const uintptr_t val = *reinterpret_cast<const uintptr_t *>(slot);
		if (!IsExecCodeAddr(val)) continue;
		if (val == prevScan) {
			++scanRep;
			continue;
		}
		if (scanRep > 0) {
			WriteCrashStr(hf, line, _snprintf_s(line, sizeof(line), _TRUNCATE,
			                                    "    ... (repeated %ux)\r\n", scanRep));
			scanRep = 0;
		}
		AppendModForAddr(loc, sizeof(loc), val);
		WriteCrashStr(hf, line, _snprintf_s(line, sizeof(line), _TRUNCATE,
		                                    "  [ESP+0x%03X] %s\r\n", static_cast<unsigned>(i * 4), loc));
		prevScan = val;
		++scanPrinted;
	}
	if (scanRep > 0) {
		WriteCrashStr(hf, line, _snprintf_s(line, sizeof(line), _TRUNCATE,
		                                    "    ... (repeated %ux)\r\n", scanRep));
	}
}

void WriteLifecycleRing(CrashFiles hf)
{
	static const char kRingHdr[] = "Recent Lifecycle Ring:\r\n";
	WriteCrashStr(hf, kRingHdr, static_cast<int>(sizeof(kRingHdr) - 1u));
	const uint32_t head = g_ringHead.load(std::memory_order_acquire);
	const uint32_t count = head < kRingCap ? head : kRingCap;
	const uint32_t start = head - count;
	char rline[160];
	for (uint32_t i = start; i < head; ++i) {
		const RingEntry &e = g_ring[i & (kRingCap - 1u)];
		const int rl = _snprintf_s(rline, sizeof(rline), _TRUNCATE,
		                           "  +%ums [T:%u] %s (0x%X, 0x%X)\r\n",
		                           e.tickMs, e.tid, EventName(e.ev), e.d0, e.d1);
		WriteCrashStr(hf, rline, rl);
	}
}

thread_local uint32_t g_sehProbeDepth = 0u;
std::atomic<bool>     g_processShuttingDown{ false };
using RtlDllShutdownFn = BOOLEAN(NTAPI *)();
RtlDllShutdownFn      g_fnRtlDllShutdown = nullptr;

bool IsProcessShuttingDown() noexcept
{
	if (g_processShuttingDown.load(std::memory_order_relaxed))
		return true;
	return g_fnRtlDllShutdown && (g_fnRtlDllShutdown() != 0);
}

using UnhandledExceptionFilterFn = LONG(WINAPI *)(EXCEPTION_POINTERS *);
UnhandledExceptionFilterFn   g_origUnhandledExceptionFilter = nullptr;
LPTOP_LEVEL_EXCEPTION_FILTER g_prevTopLevelFilter           = nullptr;

void RecordUnhandledCrash(EXCEPTION_POINTERS *ep)
{
	if (!ep || !ep->ExceptionRecord || !ep->ContextRecord)
		return;
	if (IsProcessShuttingDown())
		return;

	const DWORD code = ep->ExceptionRecord->ExceptionCode;
	if (g_sehProbeDepth > 0u && code == EXCEPTION_ACCESS_VIOLATION)
		return;
	if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
	    code != EXCEPTION_PRIV_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
	    code != EXCEPTION_STACK_OVERFLOW) {
		return;
	}

	static std::atomic<int> s_logged{0};
	if (s_logged.fetch_add(1, std::memory_order_relaxed) > 0)
		return;

	static char s_summary[256];
	s_summary[0] = '\0';

	HANDLE hf = CreateFileA(CrashLogPath(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
	                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hf != INVALID_HANDLE_VALUE) {
		SetFilePointer(hf, 0, nullptr, FILE_END);
		const CONTEXT &c = *ep->ContextRecord;
		static char loc[320];
		AppendModForAddr(loc, sizeof(loc), c.Eip);
		_snprintf_s(s_summary, sizeof(s_summary), _TRUNCATE,
		            "[AUTO-CRASH] Code=0x%08X EIP=%s Addr=0x%08X",
		            static_cast<unsigned>(code), loc,
		            static_cast<unsigned>(ep->ExceptionRecord->ExceptionInformation[1]));

		static char out[1024];
		const int len = _snprintf_s(out, sizeof(out), _TRUNCATE,
		                            "ModernCore 1.3 beta unstable by Softik Inquisitor | tg: @softik_inquisitor - Crash Observer\r\n"
		                            "Build=%s %s\r\n"
		                            "Code=0x%08X EIP=%s Addr=0x%08X TID=%lu\r\n",
		                            __DATE__, __TIME__,
		                            static_cast<unsigned>(code), loc,
		                            static_cast<unsigned>(ep->ExceptionRecord->ExceptionInformation[1]),
		                            static_cast<unsigned long>(GetCurrentThreadId()));
		// PrevLogPath rotates on every boot. Keep this trace with its title through offline retries.
		CrashFiles files{hf};
		if (g_cfg.telemetry) {
			files.pending = CreateFileA(PendingCrashPath(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
			                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (files.pending != INVALID_HANDLE_VALUE) {
				WriteCrashStr({files.pending}, s_summary, static_cast<int>(strlen(s_summary)));
				WriteCrashStr({files.pending}, "\r\n", 2);
			}
		}
		WriteCrashStr(files, out, len);
		WriteContextStackTrace(files, c);
		WriteLifecycleRing(files);
		if (files.pending != INVALID_HANDLE_VALUE) CloseHandle(files.pending);
		CloseHandle(hf);

		// Best-effort immediate upload on a fresh thread (1 MB clean stack, safe even on 0xC00000FD).
		if (g_cfg.telemetry) IssueReportNotifyCrashImmediate(s_summary);
	}
}

// Intercepts only truly unhandled exceptions (never first-chance __try/__except in third-party
// ASI plugins like NewConnectFix-ARZRP.asi or ModLoader), then forwards untouched to samp.dll / CrashInfo.
LONG WINAPI hkUnhandledExceptionFilter(EXCEPTION_POINTERS *ep)
{
	RecordUnhandledCrash(ep);
	return g_origUnhandledExceptionFilter
		? g_origUnhandledExceptionFilter(ep)
		: EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI FallbackTopLevelFilter(EXCEPTION_POINTERS *ep)
{
	RecordUnhandledCrash(ep);
	return g_prevTopLevelFilter
		? g_prevTopLevelFilter(ep)
		: EXCEPTION_CONTINUE_SEARCH;
}

// Lightweight background Hang Watchdog: detects SimThread freeze/deadlock (>= 8s without Present)
// and captures both SimThread + RenderThread stack traces automatically.
std::atomic<uint64_t> g_simBeatMs{ 0 };
std::atomic<bool>     g_wdStop{ false };
HANDLE                g_wdThread     = nullptr;
HANDLE                g_wdSimThread  = nullptr;
HANDLE                g_wdRenThread  = nullptr;
HWND                  g_wdHwnd       = nullptr;

bool CaptureThreadContextSafe(HANDLE hThread, CONTEXT &outCtx)
{
	if (!hThread) return false;
	if (SuspendThread(hThread) == static_cast<DWORD>(-1))
		return false;
	memset(&outCtx, 0, sizeof(outCtx));
	outCtx.ContextFlags = CONTEXT_FULL;
	const bool ok = GetThreadContext(hThread, &outCtx) != FALSE;
	ResumeThread(hThread);
	return ok;
}

DWORD WINAPI HangWatchdogProc(LPVOID)
{
	bool reportedCurrentHang = false;
	uint64_t lastReportedBeat = 0;

	while (!g_wdStop.load(std::memory_order_acquire)) {
		Sleep(2000);
		if (g_wdStop.load(std::memory_order_acquire))
			break;

		const uint64_t beat = g_simBeatMs.load(std::memory_order_acquire);
		if (beat == 0) continue;
		if (beat != lastReportedBeat)
			reportedCurrentHang = false;
		if (reportedCurrentHang) continue;

		const uint64_t now = GetTickCount64();
		if (now <= beat || (now - beat) < 8000ull)
			continue;
		if (g_wdHwnd && IsIconic(g_wdHwnd))
			continue;

		reportedCurrentHang = true;
		lastReportedBeat = beat;
		const bool foreground = g_wdHwnd && GetForegroundWindow() == g_wdHwnd;
		const auto progress = g_stallProgress.Sample(static_cast<uint32_t>(now));

		CONTEXT simCtx{};
		CONTEXT renCtx{};
		const bool gotSim = CaptureThreadContextSafe(g_wdSimThread, simCtx);
		const bool gotRen = CaptureThreadContextSafe(g_wdRenThread, renCtx);

		char simLoc[320] = "unknown";
		char renLoc[320] = "unknown";
		if (gotSim) AppendModForAddr(simLoc, sizeof(simLoc), simCtx.Eip);
		if (gotRen) AppendModForAddr(renLoc, sizeof(renLoc), renCtx.Eip);

		char summary[320] = {};
		_snprintf_s(summary, sizeof(summary), _TRUNCATE,
		            "[AUTO-HANG] SimThread stalled %.1fs SimEIP=%s RenEIP=%s",
		            static_cast<double>(now - beat) * 0.001, simLoc, renLoc);
		LogWarn("%s", summary);

		HANDLE hf = CreateFileA(CrashLogPath(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
		                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hf != INVALID_HANDLE_VALUE) {
			SetFilePointer(hf, 0, nullptr, FILE_END);
			char hdr[768];
			const int hl = _snprintf_s(hdr, sizeof(hdr), _TRUNCATE,
			                           "ModernCore 1.3 beta unstable by Softik Inquisitor | tg: @softik_inquisitor - Hang Watchdog\r\n"
			                           "Build=%s %s\r\n%s\r\n"
			                           "Progress started=%d fg=%d rtAgeMs=%d returnAgeMs=%d acceptedAgeMs=%d frameLo31=%u replay=%d\r\n"
			                           "\r\n=== SimThread (Main) ===\r\n",
			                           __DATE__, __TIME__, summary, progress.started, foreground, progress.renderAge,
			                           progress.attemptAge, progress.acceptedAge, progress.acceptedFrame, progress.replay);
			WriteCrashStr({hf}, hdr, hl);
			if (gotSim)
				WriteContextStackTrace({hf}, simCtx);
			else
				WriteCrashStr({hf}, "(GetThreadContext failed)\r\n", 26);

			WriteCrashStr({hf}, "\r\n=== RenderThread ===\r\n", 24);
			if (gotRen)
				WriteContextStackTrace({hf}, renCtx);
			else
				WriteCrashStr({hf}, "(GetThreadContext failed)\r\n", 26);

			WriteCrashStr({hf}, "\r\n", 2);
			WriteLifecycleRing({hf});
			CloseHandle(hf);
		}
		if (g_cfg.telemetry) IssueReportNotifyCrashImmediate(summary);
	}
	return 0;
}

} // namespace

void LogInit()
{
	g_startMs = GetTickCount();
	if (!g_cfg.logEnabled)
		return;
	AcquireSRWLockExclusive(&g_logLock);
	// Preserve previous session's log (including any appended crash trace) in %TEMP% before truncating.
	if (GetFileAttributesA(LogPath()) != INVALID_FILE_ATTRIBUTES && PrevLogPath()[0] != '\0')
		CopyFileA(LogPath(), PrevLogPath(), FALSE);
	g_logFile = CreateFileA(LogPath(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
	                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (g_logFile != INVALID_HANDLE_VALUE) {
		static const char kBanner[] =
			"========================================================================\r\n"
			"ModernCore 1.3 beta unstable by Softik Inquisitor | tg: @softik_inquisitor (https://t.me/softik_inquisitor)\r\n"
			"========================================================================\r\n";
		DWORD wr = 0;
		WriteFile(g_logFile, kBanner, static_cast<DWORD>(sizeof(kBanner) - 1u), &wr, nullptr);
	}
	ReleaseSRWLockExclusive(&g_logLock);
}

void LogMarkShutdown() noexcept
{
	g_processShuttingDown.store(true, std::memory_order_release);
}

void LogShutdown()
{
	AcquireSRWLockExclusive(&g_logLock);
	if (g_logFile != INVALID_HANDLE_VALUE) {
		CloseHandle(g_logFile);
		g_logFile = INVALID_HANDLE_VALUE;
	}
	ReleaseSRWLockExclusive(&g_logLock);
}

void LogInfo(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	WriteLine("INFO", fmt, ap);
	va_end(ap);
}

void LogWarn(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	WriteLine("WARN", fmt, ap);
	va_end(ap);
}

void LogError(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	WriteLine("ERR ", fmt, ap);
	va_end(ap);
}

void RecordLifecycle(LifecycleEvent ev, uint32_t data0, uint32_t data1)
{
	const uint32_t idx = g_ringHead.fetch_add(1, std::memory_order_acq_rel);
	RingEntry &e = g_ring[idx & (kRingCap - 1u)];
	e.tickMs = GetTickCount() - g_startMs;
	e.tid    = GetCurrentThreadId();
	e.ev     = ev;
	e.d0     = data0;
	e.d1     = data1;
}

void InstallPassiveCrashObserver()
{
	static bool s_installed = false;
	if (s_installed)
		return;
	s_installed = true;

	if (HMODULE hNt = GetModuleHandleA("ntdll.dll"))
		g_fnRtlDllShutdown = reinterpret_cast<RtlDllShutdownFn>(GetProcAddress(hNt, "RtlDllShutdownInProgress"));

	// Hook UnhandledExceptionFilter in kernelbase.dll (Win8/10/11) or kernel32.dll (Win7) so we
	// see real unhandled crashes BEFORE samp.dll / CrashInfo / aggmain replace SetUnhandledExceptionFilter,
	// while completely ignoring handled first-chance __try/__except in third-party ASI plugins.
	bool hooked = false;
	if (HMODULE kb = GetModuleHandleA("kernelbase.dll")) {
		hooked = PatchExportJump5(kb, "UnhandledExceptionFilter",
		                          reinterpret_cast<void *>(&hkUnhandledExceptionFilter),
		                          reinterpret_cast<void **>(&g_origUnhandledExceptionFilter));
	}
	if (!hooked) {
		if (HMODULE k32 = GetModuleHandleA("kernel32.dll")) {
			hooked = PatchExportJump5(k32, "UnhandledExceptionFilter",
			                          reinterpret_cast<void *>(&hkUnhandledExceptionFilter),
			                          reinterpret_cast<void **>(&g_origUnhandledExceptionFilter));
		}
	}
	if (!hooked)
		g_prevTopLevelFilter = SetUnhandledExceptionFilter(&FallbackTopLevelFilter);
}

void SehProbeEnter() noexcept { ++g_sehProbeDepth; }
void SehProbeLeave() noexcept { if (g_sehProbeDepth > 0u) --g_sehProbeDepth; }

void HangWatchdogStart(void *hwnd, void *renderThread)
{
	if (g_wdThread)
		return;
	g_stallProgress.Reset();
	g_wdHwnd = static_cast<HWND>(hwnd);
	DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
	                &g_wdSimThread, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, 0);
	if (renderThread) {
		DuplicateHandle(GetCurrentProcess(), static_cast<HANDLE>(renderThread), GetCurrentProcess(),
		                &g_wdRenThread, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, 0);
	}
	g_simBeatMs.store(GetTickCount64(), std::memory_order_release);
	g_wdStop.store(false, std::memory_order_release);
	g_wdThread = CreateThread(nullptr, 0, HangWatchdogProc, nullptr, 0, nullptr);
	if (g_wdThread)
		SetThreadPriority(g_wdThread, THREAD_PRIORITY_BELOW_NORMAL);
}

void HangWatchdogBeat()
{
	g_stallProgress.SimBeat();
	g_simBeatMs.store(GetTickCount64(), std::memory_order_release);
}

void HangWatchdogStop()
{
	g_wdStop.store(true, std::memory_order_release);
	if (g_wdThread) {
		WaitForSingleObject(g_wdThread, 2500);
		CloseHandle(g_wdThread);
		g_wdThread = nullptr;
	}
	if (g_wdSimThread) { CloseHandle(g_wdSimThread); g_wdSimThread = nullptr; }
	if (g_wdRenThread) { CloseHandle(g_wdRenThread); g_wdRenThread = nullptr; }
	g_wdHwnd = nullptr;
	g_simBeatMs.store(0, std::memory_order_release);
}

} // namespace mc
