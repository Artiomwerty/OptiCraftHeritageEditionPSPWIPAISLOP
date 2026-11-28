#pragma once
// PSP system glue shared by the game: install directory, clock, exit.
#include <cstdint>
#include <string>

namespace PspSystem
{
// Directory the EBOOT was started from, e.g. "ef0:/PSP/GAME/OptiCraft" (no trailing slash).
void setAppDirFromArgv0(const char *argv0);
const std::string &appDir();

// Milliseconds / microseconds since boot, from the PSP's system timer (monotonic).
uint32_t millis();
uint64_t micros();

// Diagnostics: adds one line to <appDir>/boot.log. Written to the file at once while the game boots;
// once frames are flowing lines are kept in RAM and written in one go (see flushLog), so logging
// never costs a frame or a Memory Stick write per line.
void bootTrace(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Writes buffered lines to boot.log now. Called on crash/hang/out-of-memory/exit and once a minute.
void flushLog();
void setLogBuffered(bool buffered);

// Writes a CRASH line (epc/ra/badvaddr) to boot.log on a fatal exception.
void installCrashHandler();

// In-memory breadcrumb ring (no file I/O): remembers the last 16 events. Dumped by the crash handler
// and the hang watchdog. Cheap enough to call from hot paths.
void crumb(const char *tag, int a, int b);
// Called once per presented frame; the watchdog thread logs a HANG line if it stops advancing.
void heartbeat();
void startWatchdog();
// Optional extra report the watchdog runs when it logs a HANG (set by the renderer).
extern void (*g_hangHook)();

// Leaves to the XMB. Safe to call from any thread.
void exitGame();
}
