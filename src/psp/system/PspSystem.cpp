#include "psp/system/PspSystem.h"

#include <pspkernel.h>
#include <psprtc.h>
#include <cstdarg>
#include <pspiofilemgr.h>
#include <cstdio>
#include <cstring>
#include <unistd.h>

extern "C" char __cwd[256]; // newlib/pspsdk libcglue's current directory

namespace
{
std::string g_appDir = "ms0:/PSP/GAME/OptiCraft";
bool g_appDirSet = false; // boot.log lines wait in RAM until the install directory is known
}

namespace PspSystem
{
void setAppDirFromArgv0(const char *argv0)
{
    if (!argv0 || !*argv0)
    {
        chdir(g_appDir.c_str());
        g_appDirSet = true;
        return;
    }
    std::string s(argv0);
    const std::size_t slash = s.find_last_of('/');
    if (slash != std::string::npos && slash > 0)
        g_appDir = s.substr(0, slash);
    // Some launchers hand over argv[0] without a device ("/PSP/GAME/OptiCraft/EBOOT.PBP"). libc then
    // has no current drive and any path without "xx0:" crashes inside __path_absolute, so always
    // work with a full "ms0:/..." directory and make it the current directory.
    if (g_appDir.find(':') == std::string::npos)
        g_appDir = std::string("ms0:") + (g_appDir.empty() || g_appDir[0] != '/' ? "/" : "") + g_appDir;
    int rc = chdir(g_appDir.c_str());
    if (rc != 0)
    {
        // chdir() is refused on some launches and leaves libc without a current directory, which makes
        // every path starting with '/' crash in __path_absolute. Set it directly.
        strncpy(__cwd, g_appDir.c_str(), sizeof(__cwd) - 1);
        __cwd[sizeof(__cwd) - 1] = 0;
    }
    g_appDirSet = true;
    char cwd[256] = "";
    if (!getcwd(cwd, sizeof(cwd))) cwd[0] = 0;
    bootTrace("setAppDir: chdir('%s')=%d cwd='%s'\n", g_appDir.c_str(), rc, cwd);
}

const std::string &appDir() { return g_appDir; }

uint64_t micros() { return static_cast<uint64_t>(sceKernelGetSystemTimeWide()); }
uint32_t millis() { return static_cast<uint32_t>(micros() / 1000u); }

// Raw sceIo logging: no libc path handling, so it works even when the C library has no usable
// current directory (which is what crashes fopen/stat on some launches).
static void rawWrite(const char *path, int flags, const char *text, int len)
{
    SceUID fd = sceIoOpen(path, flags, 0777);
    if (fd < 0)
        return;
    sceIoWrite(fd, text, len);
    sceIoClose(fd);
}

// boot.log is written in two modes. While the game boots every line goes to the file at once, so a
// hang or black screen can be located. Once frames are being presented, lines collect in RAM and
// reach the Memory Stick in one write: every open/append/close costs tens of milliseconds there
// (a dropped frame each time) and wears the card. The buffer is written out when it fills, at most
// once a minute from the frame loop, and always on a crash, hang, out-of-memory or exit.
namespace
{
constexpr int kLogBufBytes = 12 * 1024;
constexpr unsigned kLogMaxBytes = 384 * 1024; // per run
char g_logBuf[kLogBufBytes];
volatile int g_logUsed = 0;
unsigned g_logWritten = 0;
bool g_logCreated = false;
volatile bool g_logBuffered = false;
std::uint64_t g_logLastFlushUs = 0;

void logPath(char *path, int cap)
{
    snprintf(path, cap, "%s/boot.log", g_appDir.empty() ? "ms0:/PSP/GAME/OptiCraft" : g_appDir.c_str());
}

void logWriteOut(const char *text, int len)
{
    if (len <= 0)
        return;
    char path[300];
    logPath(path, sizeof(path));
    rawWrite(path, g_logCreated ? (PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND) : (PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC), text, len);
    g_logCreated = true;
}
}

void flushLog()
{
    // The mixer and watchdog threads log too; take the pending bytes with interrupts off (a few
    // microseconds) and do the slow file write outside.
    static char out[kLogBufBytes];
    static volatile int busy = 0;
    const unsigned intr = sceKernelCpuSuspendIntr();
    if (busy || !g_appDirSet)
    {
        sceKernelCpuResumeIntr(intr); // another thread is writing; these lines go out with the next flush
        return;
    }
    busy = 1;
    const int n = g_logUsed;
    if (n > 0)
        memcpy(out, g_logBuf, n);
    g_logUsed = 0;
    sceKernelCpuResumeIntr(intr);
    g_logLastFlushUs = micros();
    logWriteOut(out, n);
    busy = 0;
}

void setLogBuffered(bool buffered)
{
    if (!buffered)
        flushLog();
    g_logBuffered = buffered;
}

void bootTrace(const char *fmt, ...)
{
    if (g_logWritten >= kLogMaxBytes)
        return;
    char msg[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    char line[340];
    int n = snprintf(line, sizeof(line), "%8u ms  %s", (unsigned)millis(), msg);
    if (n <= 0)
        return;
    if (n >= (int)sizeof(line) - 1)
        n = (int)sizeof(line) - 2;
    if (line[n - 1] != '\n')
        line[n++] = '\n';
    g_logWritten += static_cast<unsigned>(n);

    bool full = false;
    {
        const unsigned intr = sceKernelCpuSuspendIntr();
        if (g_logUsed + n <= kLogBufBytes)
        {
            memcpy(g_logBuf + g_logUsed, line, n);
            g_logUsed += n;
        }
        full = g_logUsed > kLogBufBytes - 512;
        sceKernelCpuResumeIntr(intr);
    }
    if (!g_logBuffered || full)
        flushLog();
}

#include <pspdebug.h>
#include <pspthreadman.h>
#include <malloc.h>

namespace {
struct CrumbEntry { const char *tag; int a; int b; unsigned t; };
CrumbEntry g_ring[16];
volatile unsigned g_ringPos = 0;
volatile unsigned g_beat = 0;
}

void crumb(const char *tag, int a, int b)
{
    const unsigned i = g_ringPos++;
    CrumbEntry &e = g_ring[i & 15];
    e.tag = tag; e.a = a; e.b = b; e.t = (unsigned)millis();
}

void heartbeat()
{
    ++g_beat;
    // Boot is over once frames flow steadily: from here on the log is buffered.
    if (g_beat == 300)
        setLogBuffered(true);
    if (g_logUsed > 0 && g_logBuffered && micros() - g_logLastFlushUs > 60ull * 1000000ull)
        flushLog();
}

void (*g_hangHook)() = nullptr;

static int dumpRing(char *out, int cap)
{
    int n = 0;
    const unsigned pos = g_ringPos;
    for (unsigned k = 0; k < 16 && k < pos; ++k)
    {
        const CrumbEntry &e = g_ring[(pos - 1 - k) & 15];
        if (e.tag == nullptr) continue;
        const int w = snprintf(out + n, cap - n, " [%u %s %d,%d]", e.t, e.tag, e.a, e.b);
        if (w <= 0 || w >= cap - n) break;
        n += w;
    }
    return n;
}

static int watchdogMain(SceSize, void *)
{
    unsigned last = g_beat;
    int stalled = 0, reports = 0;
    for (;;)
    {
        sceKernelDelayThread(1000 * 1000);
        const unsigned now = g_beat;
        if (now != last) { last = now; stalled = 0; continue; }
        ++stalled;
        if (stalled >= 5 && (stalled - 5) % 10 == 0 && reports < 4)
        {
            ++reports;
            // No mallinfo() here: if the game froze inside malloc, the heap lock is held and the
            // watchdog would block on it too (test101 froze without a HANG line).
            char text[700];
            int n = snprintf(text, sizeof(text), "%8u ms  HANG: no frame for %d s, last:", (unsigned)millis(), stalled);
            n += dumpRing(text + n, (int)sizeof(text) - n - 2);
            text[n++] = '\n';
            flushLog();
            logWriteOut(text, n);
            if (g_hangHook) g_hangHook();
            flushLog();
        }
    }
    return 0;
}

void startWatchdog()
{
    // Higher priority than the game (0x20): it sleeps 1 s at a time, so it costs nothing, but a game
    // thread stuck in a busy loop can no longer starve it.
    const int th = sceKernelCreateThread("watchdog", watchdogMain, 0x12, 0x4000, PSP_THREAD_ATTR_USER, nullptr);
    if (th >= 0) sceKernelStartThread(th, 0, nullptr);
}

static void crashHandler(PspDebugRegBlock *r)
{
    char text[600];
    int n = snprintf(text, sizeof(text),
        "%8u ms  *** CRASH *** epc=%08lx ra=%08lx badva=%08lx cause=%08lx(code %lu) sp=%08lx a0-a3=%08lx %08lx %08lx %08lx v0=%08lx v1=%08lx\n",
        (unsigned)millis(), (unsigned long)r->epc, (unsigned long)r->r[31], (unsigned long)r->badvaddr, (unsigned long)r->cause,
        (unsigned long)((r->cause >> 2) & 0x1F), (unsigned long)r->r[29], (unsigned long)r->r[4], (unsigned long)r->r[5],
        (unsigned long)r->r[6], (unsigned long)r->r[7], (unsigned long)r->r[2], (unsigned long)r->r[3]);
    // Pending buffered lines first (written straight from the buffer: no locks in exception context).
    logWriteOut(g_logBuf, g_logUsed);
    g_logUsed = 0;
    if (n > 0) logWriteOut(text, n);
    {
        char r[500];
        int m = snprintf(r, sizeof(r), "             last:");
        m += dumpRing(r + m, (int)sizeof(r) - m - 2);
        r[m++] = '\n';
        logWriteOut(r, m);
    }
    pspDebugScreenInit();
    pspDebugScreenPrintf("%s\nCrash logged to boot.log. Press any button/wait to exit.", text);
    sceKernelDelayThread(8 * 1000 * 1000);
    sceKernelExitGame();
}
void installCrashHandler() { pspDebugInstallErrorHandler(crashHandler); }

void exitGame()
{
    flushLog();
    sceKernelExitGame();
}
}
