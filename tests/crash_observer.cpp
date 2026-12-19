// Copyright (c) 2026 Softik Inquisitor (https://t.me/softik_inquisitor). SPDX-License-Identifier: CC-BY-NC-SA-4.0 (see LICENSE).
// Regression test: crash observer must ignore caught first-chance SEH exceptions
// (e.g. NewConnectFix-ARZRP.asi, packers, ModLoader), capture real unhandled crashes
// even when another mod later calls SetUnhandledExceptionFilter (e.g. samp.dll / CrashInfo),
// and suppress exit-time crashes after LogMarkShutdown().
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#pragma comment(lib, "user32.lib")

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/config.h"
#include "core/crash_record.h"
#include "core/issue_reporter.h"
#include "core/log.h"
#include "core/patch.h"

namespace mc {

Config g_cfg{};

namespace {
char g_testLogPath[MAX_PATH]     = {};
char g_testPrevPath[MAX_PATH]    = {};
char g_testPendingPath[MAX_PATH] = {};
std::atomic<int> g_crashNotifyCount{ 0 };
char g_lastCrashSummary[256]     = {};
} // namespace

const char *LogPath()          { return g_testLogPath; }
const char *PrevLogPath()      { return g_testPrevPath; }
const char *CrashLogPath()     { return g_testLogPath; }
const char *PendingCrashPath() { return g_testPendingPath; }

void IssueReportNotifyCrashImmediate(const char *summary)
{
	g_crashNotifyCount.fetch_add(1, std::memory_order_acq_rel);
	if (summary)
		_snprintf_s(g_lastCrashSummary, sizeof(g_lastCrashSummary), _TRUNCATE, "%s", summary);
}

} // namespace mc

// Compile the REAL patch.cpp + log.cpp directly into the test binary.
#include "../src/core/patch.cpp"
#include "../src/core/log.cpp"

namespace {

int g_fails = 0;
std::atomic<int> g_downstreamFilterCalls{ 0 };

void Check(bool cond, const char *fmt, ...)
{
	if (!cond) {
		++g_fails;
		va_list ap;
		va_start(ap, fmt);
		fprintf(stderr, "[FAIL] ");
		vfprintf(stderr, fmt, ap);
		fprintf(stderr, "\n");
		va_end(ap);
	}
}

void InitTempPaths(const char *tag)
{
	char tmpDir[MAX_PATH] = {};
	GetTempPathA(MAX_PATH, tmpDir);
	const DWORD pid = GetCurrentProcessId();
	_snprintf_s(mc::g_testLogPath, sizeof(mc::g_testLogPath), _TRUNCATE,
	            "%sModernCore_test_%s_%lu.log", tmpDir, tag, static_cast<unsigned long>(pid));
	_snprintf_s(mc::g_testPrevPath, sizeof(mc::g_testPrevPath), _TRUNCATE,
	            "%sModernCore_test_%s_%lu.prev.log", tmpDir, tag, static_cast<unsigned long>(pid));
	_snprintf_s(mc::g_testPendingPath, sizeof(mc::g_testPendingPath), _TRUNCATE,
	            "%sModernCore_test_%s_%lu.pending", tmpDir, tag, static_cast<unsigned long>(pid));
	DeleteFileA(mc::g_testLogPath);
	DeleteFileA(mc::g_testPrevPath);
	DeleteFileA(mc::g_testPendingPath);
}

void CleanupTempPaths()
{
	mc::LogShutdown();
	DeleteFileA(mc::g_testLogPath);
	DeleteFileA(mc::g_testPrevPath);
	DeleteFileA(mc::g_testPendingPath);
}

std::string ReadWholeFile(const char *path)
{
	std::string out;
	HANDLE hf = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
	                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hf == INVALID_HANDLE_VALUE) return out;
	char buf[1024];
	DWORD n = 0;
	while (ReadFile(hf, buf, sizeof(buf), &n, nullptr) && n > 0)
		out.append(buf, n);
	CloseHandle(hf);
	return out;
}

__declspec(noinline) void TriggerCaughtFirstChanceAv()
{
	__try {
		volatile int *p = nullptr;
		*p = 0x12345678;
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		// Handled cleanly (simulates NewConnectFix-ARZRP.asi / packer / ModLoader SEH).
	}
}

// Simulates samp.dll / CrashInfo.SA.asi installing its own SetUnhandledExceptionFilter AFTER ModernCore.
LONG WINAPI MockDownstreamUnhandledFilter(EXCEPTION_POINTERS *)
{
	g_downstreamFilterCalls.fetch_add(1, std::memory_order_acq_rel);
	ExitThread(0x1337u);
}

DWORD WINAPI RealUnhandledAvThread(LPVOID)
{
	volatile int *p = reinterpret_cast<volatile int *>(static_cast<uintptr_t>(0x0000002Cu));
	*p = 0xCAFEBABE;
	return 0;
}

DWORD RunRealUnhandledAvOnWorkerThread()
{
	HANDLE h = CreateThread(nullptr, 0, &RealUnhandledAvThread, nullptr, 0, nullptr);
	if (!h) return 0;
	WaitForSingleObject(h, 5000);
	DWORD code = 0;
	GetExitCodeThread(h, &code);
	CloseHandle(h);
	return code;
}

int RunShutdownChild()
{
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	InitTempPaths("shutdown");
	mc::g_cfg.logEnabled = true;
	mc::g_cfg.telemetry = true; // Exercise the opted-in path with the local reporter stub.
	mc::LogInit();
	mc::InstallPassiveCrashObserver();
	SetUnhandledExceptionFilter(&MockDownstreamUnhandledFilter);
	mc::LogMarkShutdown();

	const DWORD exitCode = RunRealUnhandledAvOnWorkerThread();
	Check(exitCode == 0x1337u, "Shutdown child: downstream UEF did not run (exit=0x%lX)",
	      static_cast<unsigned long>(exitCode));
	Check(g_downstreamFilterCalls.load(std::memory_order_acquire) == 1,
	      "Shutdown child: expected downstream filter call=1, got %d",
	      g_downstreamFilterCalls.load(std::memory_order_acquire));
	Check(mc::g_crashNotifyCount.load(std::memory_order_acquire) == 0,
	      "Shutdown child: LogMarkShutdown() must suppress crash upload (got %d, summary=%s)",
	      mc::g_crashNotifyCount.load(std::memory_order_acquire), mc::g_lastCrashSummary);
	Check(GetFileAttributesA(mc::g_testPendingPath) == INVALID_FILE_ATTRIBUTES,
	      "Shutdown child: PendingCrashPath must not be created during shutdown");

	CleanupTempPaths();
	return g_fails == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "--child-shutdown") == 0)
		return RunShutdownChild();

	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	InitTempPaths("main");
	mc::g_cfg.logEnabled = true;
	mc::g_cfg.telemetry = true; // Exercise the opted-in path with the local reporter stub.
	mc::LogInit();
	mc::InstallPassiveCrashObserver();
	mc::RecordLifecycle(mc::LifecycleEvent::Boot);

	// 1) Caught first-chance SEH AV (e.g. NewConnectFix-ARZRP.asi+0x2BBB) MUST be completely ignored
	//    and MUST NOT burn the 1-shot crash logger.
	TriggerCaughtFirstChanceAv();
	Check(mc::g_crashNotifyCount.load(std::memory_order_acquire) == 0,
	      "Caught first-chance SEH AV falsely triggered crash observer (count=%d, summary=%s)",
	      mc::g_crashNotifyCount.load(std::memory_order_acquire), mc::g_lastCrashSummary);
	Check(GetFileAttributesA(mc::g_testPendingPath) == INVALID_FILE_ATTRIBUTES,
	      "Caught first-chance SEH AV falsely created PendingCrashPath");

	// 2) Another mod (samp.dll / CrashInfo.SA.asi) installs SetUnhandledExceptionFilter AFTER ModernCore.
	//    A real unhandled AV MUST still be captured by ModernCore AND chain to the downstream filter.
	SetUnhandledExceptionFilter(&MockDownstreamUnhandledFilter);
	const DWORD exitCode = RunRealUnhandledAvOnWorkerThread();
	Check(exitCode == 0x1337u, "Real unhandled AV: downstream UEF did not run (exit=0x%lX)",
	      static_cast<unsigned long>(exitCode));
	Check(g_downstreamFilterCalls.load(std::memory_order_acquire) == 1,
	      "Real unhandled AV: downstream UEF must still be invoked (got %d)",
	      g_downstreamFilterCalls.load(std::memory_order_acquire));
	Check(mc::g_crashNotifyCount.load(std::memory_order_acquire) == 1,
	      "Real unhandled AV was NOT captured after caught SEH + downstream SetUnhandledExceptionFilter (count=%d)",
	      mc::g_crashNotifyCount.load(std::memory_order_acquire));
	Check(strstr(mc::g_lastCrashSummary, "0xC0000005") != nullptr &&
	      strstr(mc::g_lastCrashSummary, "Addr=0x0000002C") != nullptr,
	      "Real unhandled AV summary mismatch: '%s'", mc::g_lastCrashSummary);
	Check(GetFileAttributesA(mc::g_testPendingPath) != INVALID_FILE_ATTRIBUTES,
	      "Real unhandled AV did not write PendingCrashPath");

	const std::string logTxt = ReadWholeFile(mc::g_testLogPath);
	Check(logTxt.find("Crash Observer") != std::string::npos &&
	      logTxt.find("Addr=0x0000002C") != std::string::npos,
	      "Real unhandled AV was not appended to ModernCore.log");

	// Two boots after an offline crash overwrite PrevLogPath. The pending trace must still match its title.
	for (int i = 0; i < 2; ++i) {
		mc::LogShutdown();
		mc::LogInit();
		mc::LogInfo("Unrelated boot %d", i);
	}
	const std::string retry = ReadWholeFile(mc::g_testPendingPath);
	Check(ReadWholeFile(mc::g_testPrevPath).find("Addr=0x0000002C") == std::string::npos,
	      "Retry fixture did not rotate the previous session");
	Check(retry.find(mc::g_lastCrashSummary) == 0 && retry.find("Crash Observer") != std::string::npos &&
	      retry.find("StackTrace (EBP walk)") != std::string::npos && retry.find("Recent Lifecycle Ring") != std::string::npos,
	      "Offline crash lost its stack after two boots");
	const std::string previous = ReadWholeFile(mc::g_testPrevPath);
	const auto offline = mc::SelectCrashRecord({}, retry, previous);
	Check(offline.title == mc::g_lastCrashSummary && offline.ownsPending &&
	      offline.trace.find("StackTrace (EBP walk)") != std::string_view::npos &&
	      offline.trace.find("Unrelated boot") == std::string_view::npos, "Retry included another session");
	const auto legacy = mc::SelectCrashRecord({}, mc::g_lastCrashSummary, logTxt);
	Check(legacy.trace == logTxt && legacy.ownsPending, "Legacy title-only marker lost its matching log");
	const auto stale = mc::SelectCrashRecord({}, mc::g_lastCrashSummary, "Code=0xC0000005 EIP=other TID=8");
	Check(stale.trace == stale.title, "Legacy title was paired with another crash");
	const auto hang = mc::SelectCrashRecord("[AUTO-HANG] SimThread stalled", retry, previous);
	Check(hang.trace == previous && !hang.ownsPending, "Hang upload must not consume a pending crash");
	const auto newer = mc::SelectCrashRecord("[AUTO-CRASH] Code=0xC00000FD", retry, previous);
	Check(!newer.ownsPending, "Immediate upload must not consume another crash");

	Check(!mc::IsPriorBootDiagnostic("[AUTO-DEGRADE]"),
	      "A runtime step-down must attach the active log, even if an older log exists");
	Check(mc::IsPriorBootDiagnostic("[AUTO-BOOT-FAIL]") && mc::IsPriorBootDiagnostic("[AUTO-BOOT-L1]"),
	      "Boot recovery must attach the interrupted session, including passive recovery");
	Check(!mc::IsPriorBootDiagnostic("[AUTO-DIAG]"),
	      "Unclassified diagnostics must not attach a different session");

	CleanupTempPaths();

	// 3) Spawn isolated child process to verify LogMarkShutdown() suppresses exit-time crashes.
	char selfPath[MAX_PATH] = {};
	GetModuleFileNameA(nullptr, selfPath, MAX_PATH);
	char cmdLine[MAX_PATH + 64] = {};
	_snprintf_s(cmdLine, sizeof(cmdLine), _TRUNCATE, "\"%s\" --child-shutdown", selfPath);
	STARTUPINFOA si{};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi{};
	if (CreateProcessA(selfPath, cmdLine, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
		WaitForSingleObject(pi.hProcess, 10000);
		DWORD childExit = 1;
		GetExitCodeProcess(pi.hProcess, &childExit);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		Check(childExit == 0u, "Shutdown suppression child process failed (exit=%lu)",
		      static_cast<unsigned long>(childExit));
	} else {
		Check(false, "Failed to spawn --child-shutdown process (err=%lu)",
		      static_cast<unsigned long>(GetLastError()));
	}

	if (g_fails != 0) {
		fprintf(stderr, "crash_observer: %d FAILURE(S)\n", g_fails);
		return 1;
	}
	printf("crash_observer: PASS (caught SEH ignored, unhandled AV captured + chained, shutdown suppressed)\n");
	return 0;
}
