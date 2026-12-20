// XellHook.cpp - in-process fix for the frame cap Wuthering Waves hands to Intel XeLL (libxell.dll) when frame generation is enabled.
// XeLL's exports are 5-byte "jmp rel32" thunks; xellSetSleepMode / xellSetFgEnabled / xellSleep are redirected to the functions below.
// The game applies a 33.3 ms frame cap (30 fps, counted per displayed frame) right after it enables frame generation and only
// replaces it when the pause menu is opened and closed. A nonzero interval arriving within 1.5 s of xellSetFgEnabled(1) is replaced by
// the interval that was in effect before.
// The fix is on for Wuthering Waves only (process path contains "Wuthering Waves"), a cap set at that moment in any other game
// is left alone.
//   IGDEXT_XELL_FIXCAP=1    apply the fix in any game;  IGDEXT_XELL_KEEPCAP=1   turn it off everywhere
// Low latency, on by default in every game with XeSS frame generation: each frame starts its CPU time before the GPU is free,
// so no frame waits in a queue (AutoPaceWait; AutoPace.h works out the wait). It does nothing while frame generation
// is off. As on the FSR routes (ffxfg/ffx_xefg*.cpp, "Low latency"), the wait is checked against the frame time and
// the latency (common/lowlat_check.h), and a game's questions to XeSS-FG's swap chain are answered as of its last
// Present (XefgAnswers.cpp).
//   IGDEXT_XELL_CAP=off     no low latency;  IGDEXT_XELL_CAP=auto:<ms>  start each frame <ms> earlier (later if negative)
//   IGDEXT_XELL_CAP=<us>    instead: at least this interval per displayed frame (XeLL's frame cap, in both of its modes),
//                           up to 1000000; any other value turns both off
//   IGDEXT_XELL_CHECK=0     the low latency's wait is not checked. By default it is checked by its direct reading
//                           wherever the GPU's side is watched (IGDEXT_XELL_GPU), by taking it away now and then
//                           elsewhere (common/lowlat_check.h); ab: by taking it away everywhere, with the direct
//                           reading in the log next to it ("low latency: direct (ab) ..."), to compare the two
//   IGDEXT_XELL_LATE=0      at 4x and above, the time a frame's Present call stands is not taken off the start of
//                           the next frames (AutoPace.h, lateMs)
//   IGDEXT_XELL_GPU=1       with the low latency: a frame also starts no sooner than its work is due at the GPU
//                           (AutoPace.h, gpuMoreMs; GpuSide.cpp measures on the game's queue when the GPU gets to
//                           each submission); log: only measured and logged. Off unless set
//   IGDEXT_XELL_HZ=<Hz>     with the low latency: no more images a second than this, so that frame generation makes
//                           no image the display has no refresh for (AutoPace.h, capHz); display: the rate of the
//                           display mode. Off unless set
//   IGDEXT_XELL_POLLS=0     the swap chain answers the game itself
//   IGDEXT_XELL_LOG=1       append the parameters the game passes and xellSleep timing (real frame rate) to C:\igdext_xell.log;
//                           with it, XInputGetState is watched too, for a second latency figure: from where the game
//                           reads its input to the end of the frame's present (InputWatch below)
//   IGDEXT_XELL_LOG=2       debug build only (IGDEXT_DEBUG): also XeLL's frame reports as they are, once a second for
//                           the first 5 minutes after frame generation came on (ReportsDump below), to see what the
//                           low latency's wait works from; with IGDEXT_XELL_GPU the GPU's side of the same frames
//   IGDEXT_XELL_AB=<s>:<what>   debug build only: a part of the wait on and off in turn, <s> seconds each (10 at least),
//                           and a line with the frame time and the latency of each stretch (AbFrame below). <what>:
//                           gpu (needs IGDEXT_XELL_GPU), late, margin=<ms> (IGDEXT_XELL_CAP=auto:<ms> on and off)
//   IGDEXT_XELL_LATE_KEEP=<ms>, IGDEXT_XELL_LATE_SHARE=<0.05 - 0.6>   debug build only: what the time inside
//                           Present keeps over its floor (1.25), and of which share of the reports' Presents (0.2)
//   IGDEXT_XELL_WAITS=1     debug build only: what the game's threads wait for (WaitProbe.cpp), with IGDEXT_XELL_LOG
// The package's own frame generation DLL (ffxfg/ffx_xefg*.cpp, the FSR routes) sets the game's frame start itself, by
// keeping the game in Present ("Low latency" there), and registers its XeLL context with IgdextXellExternalPacing:
// xellSleep of such a context gets no AutoPaceWait.
// The hooks on libxess_fg.dll are in XefgHook.cpp; XellHook.h says what else is where.
#include "Stdafx.h"
#include "Trace.h"
#include "XellHook.h"
#include "AutoPace.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>

#pragma pack(push, 1)
struct XellSleepParams { uint32_t minimumIntervalUs; uint32_t flags; }; // flags bit0 = bLowLatencyMode, bit1 = bLowLatencyBoost
#pragma pack(pop)
typedef uint32_t (*PFN_XellSet)(void*, const XellSleepParams*);
typedef uint32_t (*PFN_XellSleep)(void*, uint32_t);
typedef uint32_t (*PFN_XellFg)(void*, uint32_t, uint32_t);

static PFN_XellSet g_origSet; static PFN_XellSleep g_origSleep; static PFN_XellFg g_origFg;
static uint32_t g_capUs = 0;
static volatile uint32_t g_xellIntervalUs = 0;   // the interval XeLL was last given (minimumIntervalUs as passed on; 0: no frame cap)
static bool g_capBad = false;
// the low latency's wait (AutoPace.h): its state, the margin of IGDEXT_XELL_CAP=auto:<ms>, and the check of the wait
// (IGDEXT_XELL_CHECK=0: g_pace.chk.on = false)
static AutoPace g_pace;
static bool g_hzDisplay = false;    // IGDEXT_XELL_HZ=display: g_pace.capHz follows the display mode
#ifdef IGDEXT_DEBUG
static bool g_logReports = false;   // IGDEXT_XELL_LOG=2
// IGDEXT_XELL_AB
static double g_abSec = 0; static int g_abWhat = 0; static double g_abMargin = 0;   // what: 1 gpu, 2 late, 3 margin
#endif
static uint32_t g_mfg = 0;   // generated frames per rendered frame, 0 = frame generation off
static bool g_fixCap = false; static uint32_t g_effInterval = 0, g_savedInterval = 0; static ULONGLONG g_fgOnTick = 0;
static volatile LONG g_sleepCalls = 0;
typedef uint32_t (*PFN_XellSetLog)(void*, uint32_t, void (*)(const char*, uint32_t));
static PFN_XellSetLog g_setLog;   // xellSetLoggingCallback: XeLL's own messages go to the log with IGDEXT_XELL_LOG
// xellGetFramesReports: per-frame time stamps (ns) XeLL collects (XellFrameReport, AutoPace.h); with IGDEXT_XELL_LOG the
// average time from the start of a frame's simulation to the end of its present (the latency XeLL itself works on) is
// logged every 100 frames
typedef uint32_t (*PFN_XellReports)(void*, XellFrameReport*);
typedef LONG (NTAPI* PFN_NtDelayExecution)(BOOLEAN alertable, PLARGE_INTEGER interval);   // ntdll; negative = relative, 100 ns
static PFN_XellReports g_reports;

static void XellLogCb(const char* msg, uint32_t level)
{
    if (msg) XLog("XeLL[%u] %s", level, msg);
}

// IGDEXT_XELL_LOG: where the game reads its input. XInputGetState of Wine's xinput DLLs is hooked (they start with an
// 8-byte hot-patch no-op: a jump to the hook goes there, the original runs from behind it) and the time of each call is
// kept. The latency line then has a second figure next to simulation start -> present end: from the frame's input read
// (the first XInputGetState from 1 ms before its simulation start on) to the end of its present, and how long after the
// simulation start that read came. It is the check that such a read marks the start of a frame, for the routes where a
// game sends XeLL no markers (the FSR routes time their frames from where Present returns to the game, see
// ffxfg/ffx_xefg*.cpp).
namespace
{
struct InputRead { uint64_t ns; uint32_t tid; };
InputRead g_inputReads[1024];
volatile LONG g_inputN = 0;
void* g_inputOrig[6];

uint64_t NowNs()
{
    LARGE_INTEGER now, qf; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&qf);
    return (uint64_t) (now.QuadPart / qf.QuadPart) * 1000000000ull + (uint64_t) (now.QuadPart % qf.QuadPart) * 1000000000ull / (uint64_t) qf.QuadPart;
}

template <int I> DWORD WINAPI Hook_XInputGetState(DWORD index, void* state)
{
    const LONG n = InterlockedIncrement(&g_inputN) - 1;
    InputRead& r = g_inputReads[n & 1023];
    r.tid = GetCurrentThreadId(); r.ns = NowNs();
    return ((DWORD (WINAPI*)(DWORD, void*)) g_inputOrig[I])(index, state);
}

const struct { const wchar_t* dll; const char* name; void* hook; } kInputHooks[6] = {
    { L"xinput1_4.dll", "XInputGetState", (void*) Hook_XInputGetState<0> }, { L"xinput1_3.dll", "XInputGetState", (void*) Hook_XInputGetState<1> },
    { L"xinput9_1_0.dll", "XInputGetState", (void*) Hook_XInputGetState<2> }, { L"xinputuap.dll", "XInputGetState", (void*) Hook_XInputGetState<3> },
    { L"xinput1_4.dll", "XInputGetStateEx", (void*) Hook_XInputGetState<4> }, { L"xinput1_3.dll", "XInputGetStateEx", (void*) Hook_XInputGetState<5> },
};
bool g_inputDone[6];
}

// called now and then from the log path: a game loads its input library late
static void InputWatch()
{
    for (int i = 0; i < 6; ++i)
    {
        if (g_inputDone[i]) continue;
        HMODULE m = GetModuleHandleW(kInputHooks[i].dll);
        if (!m) continue;
        g_inputDone[i] = true;
        uint8_t* p = (uint8_t*) GetProcAddress(m, kInputHooks[i].name);
        static const uint8_t kHot[8] = { 0x48, 0x8d, 0xa4, 0x24, 0, 0, 0, 0 };   // lea rsp,[rsp+0]
        const bool hot = p && memcmp(p, kHot, 8) == 0;
        // somebody's jump of the same kind is there already (the frame generation DLL's trace, ffxfg/ffx_trace.h): ours
        // goes in front of it
        const bool taken = p && p[0] == 0xE9 && p[5] == 0x0F && p[6] == 0x1F && p[7] == 0x00;
        const intptr_t d = p ? (uint8_t*) kInputHooks[i].hook - (p + 5) : 0;
        DWORD old;
        if (!(hot || taken) || d > INT32_MAX || d < INT32_MIN || !SelfModule(GET_MODULE_HANDLE_EX_FLAG_PIN) ||
            !VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old))
        { XLog("input: %ls!%s not watched (not there, or no hot-patch start)", kInputHooks[i].dll, kInputHooks[i].name); continue; }
        g_inputOrig[i] = hot ? p + 8 : p + 5 + *(int32_t*) (p + 1);
        // jmp rel32 and a 3-byte no-op in the place of the 8-byte one, in one write
        InterlockedExchange64((volatile LONG64*) p, (LONG64) (0xE9ull | ((uint64_t) (uint32_t) (int32_t) d << 8) | (0x001F0Full << 40)));
        VirtualProtect(p, 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p, 8);
        XLog("input: %ls!%s watched", kInputHooks[i].dll, kInputHooks[i].name);
    }
}

// the input read of the frame whose simulation started at simS and whose present ended at prE: the first one from
// 1 ms before the start on, by the thread `tid` (0 = any)
static uint64_t InputReadOf(uint64_t simS, uint64_t prE, uint32_t tid)
{
    uint64_t best = 0;
    const LONG n = g_inputN;
    for (LONG k = 0; k < 1024 && k < n; ++k)
    {
        const InputRead& r = g_inputReads[k];
        if (r.ns + 1000000ull < simS || r.ns >= prE || (tid && r.tid != tid)) continue;
        if (!best || r.ns < best) best = r.ns;
    }
    return best;
}

static uint32_t Hook_SetFg(void* ctx, uint32_t a, uint32_t b)
{
    static int n = 0;
    if (n++ < 12 || (n % 600) == 0) XLog("xellSetFgEnabled ctx=%p a=%u b=%u", ctx, a, b);
    if (a == 1) { g_savedInterval = g_effInterval; g_fgOnTick = GetTickCount64(); }
    g_mfg = a == 1 ? b : 0;
    g_fgSource = "xellSetFgEnabled"; InterlockedExchange(&g_fgState, g_mfg != 0);
    return g_origFg(ctx, a, b);
}

static uint32_t Hook_SetSleepMode(void* ctx, const XellSleepParams* p)
{
    if (!p) return g_origSet(ctx, p);
    XellSleepParams q = *p;
    XLog("xellSetSleepMode ctx=%p game: minimumIntervalUs=%u lowLatency=%u boost=%u", ctx, p->minimumIntervalUs, p->flags & 1, (p->flags >> 1) & 1);
    if (g_fixCap && q.minimumIntervalUs != 0 && g_fgOnTick && GetTickCount64() - g_fgOnTick < 1500)
    { XLog("   -> frame cap %u us set right after frame generation was enabled: keeping %u us", q.minimumIntervalUs, g_savedInterval); q.minimumIntervalUs = g_savedInterval; }
    g_effInterval = q.minimumIntervalUs;
    if (q.minimumIntervalUs < g_capUs)
    { XLog("   -> IGDEXT_XELL_CAP: %u us instead of %u us", g_capUs, q.minimumIntervalUs); q.minimumIntervalUs = g_capUs; }
    g_xellIntervalUs = q.minimumIntervalUs;
    return g_origSet(ctx, &q);
}

#ifdef IGDEXT_DEBUG
// IGDEXT_XELL_LOG=2: XeLL's frame reports as they are, once a second for the first kDumpS seconds after frame
// generation came on: per report the frame's id and its six time stamps in ns (simulation start and end, render submit
// start and end, present start and end; 0 = not there yet), and what the pacer started that frame with: the wait it
// made and how much earlier than "just in time" the start was (AutoPace::ring; -1 = not one of the last 128 frames
// it started). For reading what the low latency's wait works from, e.g. whether a frame had a queue in front of the
// render thread (render submit start right at the present end of the frame before) or came late.
static void ReportsDump(const XellFrameReport* r, uint32_t frame, uint64_t nowNs)
{
    const uint64_t kDumpS = 300;
    static uint64_t since = 0, last = 0; static int said = -1; static uint32_t n = 0;
    const int fgOn = g_fgState == 1;
    if (fgOn != said) { said = fgOn; since = nowNs; last = 0; }
    if (!fgOn || nowNs - since > kDumpS * 1000000000ull || (last && nowNs - last < 1000000000ull)) return;
    last = nowNs;
    // one write for all of it: the log file is opened and closed for each XLog
    static char text[64 * 176 + 8];
    int o = 0;
    ++n;
    for (int i = 0; i < 64; ++i)
    {
        if (!r[i].id) continue;
        const AutoPace::Started& s = g_pace.ring[r[i].id % AutoPace::kRing];
        const bool ours = s.id == r[i].id;
        const int k = snprintf(text + o, sizeof(text) - o, "\nrep %u %u %llu %llu %llu %llu %llu %llu %.3f %.3f", n, r[i].id, (unsigned long long) r[i].simS,
                               (unsigned long long) r[i].simE, (unsigned long long) r[i].rsS, (unsigned long long) r[i].rsE, (unsigned long long) r[i].prS,
                               (unsigned long long) r[i].prE, ours ? s.wait : -1.0, ours ? s.early : -1.0);
        if (k < 0 || k >= (int) sizeof(text) - o) break;   // a line that does not fit is left out, and the rest with it
        o += k;
    }
    text[o] = 0;
    XLog("reports #%u at %llu ns, xellSleep frame %u, margin %.2f ms, cut %.2f ms, CPU term %.2f ms; per line: rep <#> <id> simS simE rsS rsE prS prE (ns) "
         "wait early (ms)%s",
         n, (unsigned long long) nowNs, frame, g_pace.marginMs, g_pace.chk.shortMs, g_pace.lastCpu, text);
    if (g_gpuSide) GpuSideDump(nowNs);
}
#endif

#ifdef IGDEXT_DEBUG
// IGDEXT_XELL_AB=<s>:<what>: one part of the wait on and off in turn within a launch, so that its frame time and its
// latency are read off one launch (launches differ by more than the part moves). Called once a frame, before the
// wait is worked out; the first 3 s of a stretch do not count (the part settles). The line of a stretch: its frames,
// the frame time (xellSleep to xellSleep), XeLL's simulation start -> present end, and what the wait was made of.
static double g_abGpuAfter = 0, g_abGpuStart = 0, g_abGpuEnd = 0; static int g_abGpuN = 0;   // the GPU's side, all frames so far
static void AbFrame(uint64_t nowNs)
{
    static uint64_t from = 0; static bool on = false; static int n = 0, nLat = 0, nGpu0 = 0, nT = 0;
    static double sumDt = 0, sumLat = 0, sumWait = 0, sumLateMs = 0, sumGpuMs = 0, gA = 0, gS = 0, gE = 0, gT = 0;
    if (!g_abSec || g_fgState != 1) { from = 0; return; }
    const auto set = [](bool o)
    {
        if (g_abWhat == 1) g_pace.gpu = o ? 1 : 2;
        else if (g_abWhat == 2) g_pace.late = o;
        else g_pace.marginMs = o ? g_abMargin : 0;
    };
    if (!from) { from = nowNs; on = false; set(on); n = nLat = 0; sumDt = sumLat = sumWait = sumLateMs = sumGpuMs = 0; return; }
    const double sec = (double) (nowNs - from) / 1e9;
    if (sec >= 3.0 && g_pace.dtMs > 0 && g_pace.dtMs < 250)
    {
        if (!n) { nGpu0 = g_abGpuN; gA = g_abGpuAfter; gS = g_abGpuStart; gE = g_abGpuEnd; gT = g_pace.totGpuTight; nT = g_pace.totGpuTightN; }
        ++n; sumDt += g_pace.dtMs; sumWait += g_pace.waitedMs; sumLateMs += g_pace.lateMs; sumGpuMs += g_pace.gpuMoreMs;
        if (g_pace.lastLatMs > 0) { sumLat += g_pace.lastLatMs; ++nLat; }
    }
    if (sec < g_abSec) return;
    // the GPU's side of the stretch
    const int ng = g_abGpuN - nGpu0, nt = g_pace.totGpuTightN - nT;
    char gpu[260] = "";
    if (n && ng > 0)
        snprintf(gpu, sizeof(gpu), ", Present end -> GPU done %.2f ms, first work %.2f and XeSS-FG's work %.2f ms ahead of the GPU (%d frames), "
                 "a sampled frame's work %.2f ms in the queue at the least (%d frames)",
                 (g_abGpuAfter - gA) / ng, (g_abGpuStart - gS) / ng, (g_abGpuEnd - gE) / ng, ng, nt > 0 ? (g_pace.totGpuTight - gT) / nt : 0.0, nt);
    XLog("ab: %s %s for %.1f s: %d frames, frame %.3f ms, start -> present end %.2f ms (%d frames), waited %.2f ms a frame (inside-Present term "
         "%.2f ms, GPU term %.2f ms)%s",
         g_abWhat == 1 ? "the GPU's side" : g_abWhat == 2 ? "the time inside Present" : "the margin", on ? "ON" : "off", sec, n,
         n ? sumDt / n : 0.0, nLat ? sumLat / nLat : 0.0, nLat, n ? sumWait / n : 0.0, n ? sumLateMs / n : 0.0, n ? sumGpuMs / n : 0.0, gpu);
    on = !on; set(on); from = nowNs; n = nLat = 0; sumDt = sumLat = sumWait = sumLateMs = sumGpuMs = 0;
}
#endif

// IGDEXT_XELL_CAP=auto, the low latency's wait: after XeLL's own sleep the game is held until its next frame should
// start. When that is, AutoPace.h works out (and says how); here are the clock, XeLL's reports and the wait itself.
// xellMs: how long XeLL's own sleep took for this frame (the check's direct reading leaves out a frame that XeLL's
// interval held back)
static void AutoPaceWait(void* ctx, uint32_t frame, double xellMs)
{
    static XellFrameReport r[64];
    LARGE_INTEGER now, qf; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&qf);
    const uint64_t nowNs = (uint64_t) (now.QuadPart / qf.QuadPart) * 1000000000ull + (uint64_t) (now.QuadPart % qf.QuadPart) * 1000000000ull / (uint64_t) qf.QuadPart;
    // XeSS-FG's own switch first, XeLL's otherwise; neither seen = off
    if (!g_pace.Start(nowNs, g_fgState == 1, g_reports != nullptr, (const char*) g_fgSource, XLog)) return;
    memset(r, 0, sizeof(r));
    if (g_reports(ctx, r) != 0) return;
    g_pace.genFrames = (int) g_xefgGenFrames;
    g_pace.xellHeldMs = xellMs; g_pace.xellInterval = g_xellIntervalUs != 0;
    if (g_hzDisplay)
    {
        // the display mode's rate, asked again every 600 frames (a game or the user can change the mode)
        static uint32_t calls = 0;
        if (calls++ % 600 == 0)
        {
            DEVMODEA dm = {}; dm.dmSize = sizeof(dm);
            const double hz = EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 20 ? (double) dm.dmDisplayFrequency : 0;
            if (hz != g_pace.capHz) { g_pace.capHz = hz; XLog("low latency: the display mode is at %.0f Hz (IGDEXT_XELL_HZ=display)%s", hz, hz > 0 ? "" : ": no rate"); }
        }
    }
    if (g_gpuSide)
    {
        GpuSideFrame f;
        while (GpuSideNext(&f))
        {
            g_pace.Gpu(f.start, f.end, f.gpu, f.after, f.turn);
#ifdef IGDEXT_DEBUG
            g_abGpuAfter += f.after; g_abGpuStart += f.start; g_abGpuEnd += f.end; ++g_abGpuN;
#endif
        }
        static GpuStamps stamps[AutoPace::kGpuRing];
        g_pace.GpuFrames(stamps, GpuSideStamps(stamps, AutoPace::kGpuRing));
    }
#ifdef IGDEXT_DEBUG
    AbFrame(nowNs);
#endif
    const double sleepMs = g_pace.Wait(r, frame, XLog);
#ifdef IGDEXT_DEBUG
    if (g_logReports) ReportsDump(r, frame, nowNs);
#endif
    if (sleepMs < 0) return;
    if (sleepMs > 0)
    {
        // NtDelayExecution in 100 ns units (Sleep takes whole milliseconds, which left 1.5-2.5 ms to spin on a SoC whose
        // CPU and GPU share one power limit); it stops short by the late wake-up seen recently, a maximum that decays,
        // and only that is spun
        static PFN_NtDelayExecution delay = (PFN_NtDelayExecution) GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtDelayExecution");
        static double lateMs = 1.0;
        const LONGLONG until = now.QuadPart + (LONGLONG) (sleepMs * qf.QuadPart / 1000.0);
        const double slack = std::min(2.0, std::max(0.2, lateMs + 0.2));
        LARGE_INTEGER t;
        if (sleepMs > slack)
        {
            const double askMs = sleepMs - slack;
            QueryPerformanceCounter(&t);
            const LONGLONG from = t.QuadPart;
            if (delay) { LARGE_INTEGER rel; rel.QuadPart = -(LONGLONG) (askMs * 10000.0); delay(FALSE, &rel); }
            else Sleep((DWORD) askMs);
            QueryPerformanceCounter(&t);
            lateMs = std::max((t.QuadPart - from) * 1000.0 / qf.QuadPart - askMs, lateMs * 0.98);
        }
        QueryPerformanceCounter(&t);
        const LONGLONG spinFrom = t.QuadPart;
        while (t.QuadPart < until) { SwitchToThread(); QueryPerformanceCounter(&t); }
        g_pace.Slept((t.QuadPart - now.QuadPart) * 1000.0 / qf.QuadPart, (t.QuadPart - spinFrom) * 1000.0 / qf.QuadPart);
    }
    g_pace.Done(XLog);
}

// XeLL contexts whose caller paces the frame start itself (IgdextXellExternalPacing), looked up on every xellSleep
static PtrSlots g_extPaced;

extern "C" void IgdextXellExternalPacing(void* ctx, int on)
{
    if (!ctx) return;
    if (!on)
    {
        if (g_extPaced.Remove(ctx)) XLog("xell context %p: frame start no longer paced by its caller", ctx);
        return;
    }
    const int added = g_extPaced.Add(ctx);
    if (added > 0) XLog("xell context %p: frame start paced by its caller (no AutoPaceWait)", ctx);
    else if (added < 0) XLog("xell context %p: no free slot, AutoPaceWait stays on for it", ctx);
}

// XeLL's own xellSleep, and how long it took (ms)
static uint32_t XellSleepTimed(void* ctx, uint32_t frame, double* ms)
{
    LARGE_INTEGER a, b, f; QueryPerformanceCounter(&a);
    const uint32_t rr = g_origSleep(ctx, frame);
    QueryPerformanceCounter(&b); QueryPerformanceFrequency(&f);
    *ms = (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart;
    return rr;
}

static uint32_t Hook_Sleep(void* ctx, uint32_t frame)
{
    LONG n = InterlockedIncrement(&g_sleepCalls);
    const bool pace = g_capAuto && !g_extPaced.Has(ctx);
    double xellMs = 0;
    if (!g_log) { const uint32_t rr = XellSleepTimed(ctx, frame, &xellMs); if (pace) AutoPaceWait(ctx, frame, xellMs); return rr; }
    if (n == 1 && g_setLog) XLog("xellSetLoggingCallback(debug) -> %u", g_setLog(ctx, 0, XellLogCb));
    if (n < 5 || (n % 600) == 0) XLog("xellSleep call #%ld frame=%u", (long) n, frame);
    LARGE_INTEGER qa, qb, qf; QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&qa);
    uint32_t rr = XellSleepTimed(ctx, frame, &xellMs);
    if (pace) AutoPaceWait(ctx, frame, xellMs);
    QueryPerformanceCounter(&qb);
    static double sum = 0, mx = 0; static int cnt = 0; static LARGE_INTEGER t0;
    double d = (qb.QuadPart - qa.QuadPart) * 1000.0 / qf.QuadPart;
    if (!t0.QuadPart) t0 = qa;
    sum += d; if (d > mx) mx = d; ++cnt;
    if (cnt == 100)
    {
        double wall = (qb.QuadPart - t0.QuadPart) * 1000.0 / qf.QuadPart;
        XLog("xellSleep stats: 100 calls in %.0f ms (%.1f ms/frame), blocked avg %.2f ms max %.2f ms = %.0f%% of wall", wall, wall / 100, sum / 100, mx, 100.0 * sum / wall);
#ifdef IGDEXT_DEBUG
        if (g_waitProbe) WaitProbeReport(100);
#endif
        if (g_reports)
        {
            static XellFrameReport r[64];
            memset(r, 0, sizeof(r));
            if (g_reports(ctx, r) == 0)
            {
                double lat = 0, sub = 0; int k = 0;
                for (int i = 0; i < 64; ++i)
                {
                    if (!r[i].id || !r[i].simS || r[i].prE <= r[i].simS || r[i].prE - r[i].simS > 1000000000ull) continue;
                    lat += (r[i].prE - r[i].simS) / 1e6; sub += (r[i].rsS > r[i].simS ? (r[i].rsS - r[i].simS) / 1e6 : 0); ++k;
                }
                if (k) XLog("xell latency: simulation start -> present end avg %.1f ms (sim -> render submit %.1f ms) over %d frames", lat / k, sub / k, k);
                // the same from the input read of each frame, by the thread that reads once a frame: of the threads with
                // a read in at least 8 of 10 of these frames, the one with the fewest reads in their time (a game can
                // have another thread that polls the controller more often: Resident Evil Requiem)
                InputWatch();
                uint64_t from = ~0ull, to = 0;
                for (int i = 0; i < 64; ++i)
                {
                    if (!r[i].id || !r[i].simS || r[i].prE <= r[i].simS) continue;
                    from = std::min(from, r[i].simS); to = std::max(to, r[i].prE);
                }
                uint32_t tid = 0; int fewest = 0;
                uint32_t tried[8] = {}; int nTried = 0;
                const LONG nIn = g_inputN;
                for (LONG a = 0; a < 1024 && a < nIn && nTried < 8; a += 13)
                {
                    const uint32_t t = g_inputReads[a].tid;
                    bool seen = false;
                    for (int j = 0; j < nTried; ++j) seen |= tried[j] == t;
                    if (seen) continue;
                    tried[nTried++] = t;
                    int c = 0, frames = 0;
                    for (LONG b = 0; b < 1024 && b < nIn; ++b) c += g_inputReads[b].tid == t && g_inputReads[b].ns >= from && g_inputReads[b].ns < to;
                    for (int i = 0; i < 64; ++i)
                        if (r[i].id && r[i].simS && r[i].prE > r[i].simS && InputReadOf(r[i].simS, r[i].prE, t)) ++frames;
                    if (frames * 10 >= k * 8 && (!tid || c < fewest)) { tid = t; fewest = c; }
                }
                double inLat = 0, inAfter = 0; int ki = 0;
                for (int i = 0; tid && i < 64; ++i)
                {
                    if (!r[i].id || !r[i].simS || r[i].prE <= r[i].simS || r[i].prE - r[i].simS > 1000000000ull) continue;
                    const uint64_t in = InputReadOf(r[i].simS, r[i].prE, tid);
                    if (!in) continue;
                    inLat += (r[i].prE - in) / 1e6; inAfter += ((double) in - (double) r[i].simS) / 1e6; ++ki;
                }
                if (ki) XLog("input latency: input read (XInputGetState, thread %lu) -> present end avg %.1f ms, the read %.1f ms after the simulation start, over %d of %d frames", (unsigned long) tid, inLat / ki, inAfter / ki, ki, k);
            }
        }
        sum = mx = 0; cnt = 0; t0 = qb;
    }
    return rr;
}

static DWORD WINAPI XellThread(LPVOID)
{
    HANDLE ev = WatchStart(WATCH_XELL);
    const ULONGLONG deadline = GetTickCount64() + kWatchTotalMs;
    HMODULE m = nullptr;
    // the check first: the library may have been loaded before the notification was in place; after the last wait it
    // is the final check. A reference is taken (as XefgInstallHooks does): the library must not be unloaded between
    // here and the patching 200 ms later
    while (!(GetModuleHandleExW(0, L"libxell.dll", &m) && m) && WatchWait(ev, deadline, 100)) m = nullptr;
    if (ev) WatchStop();
    if (!m) { XLog("libxell.dll never loaded"); return 0; }
    XLog("libxell.dll found at %p", m);
    Sleep(200);
    auto set = (void*) GetProcAddress(m, "xellSetSleepMode");
    auto slp = (void*) GetProcAddress(m, "xellSleep");
    auto fg = (void*) GetProcAddress(m, "xellSetFgEnabled");
    if (!set || !slp || !fg) { XLog("XeLL exports missing"); FreeLibrary(m); return 0; }
    g_setLog = (PFN_XellSetLog) GetProcAddress(m, "xellSetLoggingCallback");
    g_reports = (PFN_XellReports) GetProcAddress(m, "xellGetFramesReports");
    // the original pointers are stored before each jmp goes live (PatchThunk writes *orig first): xellSleep runs on
    // the render thread every frame and must never find a null original
    PatchThunk(slp, (void*) Hook_Sleep, (void**) &g_origSleep, "xellSleep");
    PatchThunk(set, (void*) Hook_SetSleepMode, (void**) &g_origSet, "xellSetSleepMode");
    PatchThunk(fg, (void*) Hook_SetFg, (void**) &g_origFg, "xellSetFgEnabled");
    FreeLibrary(m);
    return 0;
}

void StartXellHook()
{
    char b[32] = {};
    if (GetEnvironmentVariableA("IGDEXT_XELL_LOG", b, sizeof(b)) > 0) g_log = true;
#ifdef IGDEXT_DEBUG
    g_logReports = g_log && atoi(b) >= 2;
#endif
    char exe[MAX_PATH] = {}; GetModuleFileNameA(nullptr, exe, MAX_PATH);
    g_fixCap = strstr(exe, "Wuthering Waves") != nullptr;
    if (GetEnvironmentVariableA("IGDEXT_XELL_FIXCAP", b, sizeof(b)) > 0 && atoi(b)) g_fixCap = true;
    if (GetEnvironmentVariableA("IGDEXT_XELL_KEEPCAP", b, sizeof(b)) > 0 && atoi(b)) g_fixCap = false;
    const DWORD capLen = GetEnvironmentVariableA("IGDEXT_XELL_CAP", b, sizeof(b));
    if (capLen > 0 && capLen < sizeof(b))
    {
        if (!strncmp(b, "auto", 4) && (b[4] == 0 || b[4] == ':')) { if (b[4] == ':') g_pace.marginMs = atof(b + 5); }
        else if (!_stricmp(b, "off") || !strcmp(b, "0")) g_capAuto = false;
        else
        {
            // a fixed cap replaces the pacing; only a plain number up to 1 s per displayed frame, anything else (a
            // negative number, a typo, ms written as us) would hold the game at seconds per frame and turns it all off
            char* end = nullptr;
            const unsigned long us = b[0] >= '0' && b[0] <= '9' ? strtoul(b, &end, 10) : 0;
            g_capAuto = false;
            if (end && *end == 0 && us <= 1000000) g_capUs = (uint32_t) us;
            else g_capUs = 0, g_capBad = true;
        }
    }
    // XeSS-FG's Present on a thread of the shim (XefgAnswers.cpp) is not part of the low latency: it is read before the
    // return below, which leaves the XeLL hooks out while the low latency is off (it needs XeSS-FG's hooks only,
    // StartXefgHook)
    if (GetEnvironmentVariableA("IGDEXT_XEFG_ASYNC", b, sizeof(b)) > 0 && atoi(b)) g_xefgAsync = true;
    if (!g_fixCap && !g_log && !g_capUs && !g_capAuto) return;
    // IGDEXT_XELL_CHECK: 0 (or anything that is no number) not checked, ab the check that takes the wait away with the
    // direct reading in the log next to it; by default the direct reading where the GPU's side gives one
    const DWORD checkLen = GetEnvironmentVariableA("IGDEXT_XELL_CHECK", b, sizeof(b));
    if (checkLen > 0 && checkLen < sizeof(b))
    {
        if (!_stricmp(b, "ab")) g_pace.chk.direct = 2;
        else if (!atoi(b)) g_pace.chk.on = false;
    }
    if (GetEnvironmentVariableA("IGDEXT_XELL_LATE", b, sizeof(b)) > 0 && !atoi(b)) g_pace.late = false;
    if (g_capAuto && GetEnvironmentVariableA("IGDEXT_XELL_GPU", b, sizeof(b)) > 0)
        g_gpuSide = !_stricmp(b, "log") ? 2 : atoi(b) == 1 ? 1 : 0;
    g_pace.gpu = g_gpuSide;
#ifdef IGDEXT_DEBUG
    if (GetEnvironmentVariableA("IGDEXT_XELL_LATE_KEEP", b, sizeof(b)) > 0 && atof(b) >= 0 && atof(b) <= 10) g_pace.lateKeepMs = atof(b);
    if (GetEnvironmentVariableA("IGDEXT_XELL_LATE_SHARE", b, sizeof(b)) > 0 && atof(b) >= 0.05 && atof(b) <= 0.6) g_pace.lateShare = atof(b);
    if (GetEnvironmentVariableA("IGDEXT_XELL_AB", b, sizeof(b)) > 0 && atof(b) >= 10)
    {
        const char* w = strchr(b, ':');
        g_abWhat = !w ? 0 : !strcmp(w + 1, "gpu") ? 1 : !strcmp(w + 1, "late") ? 2 : !strncmp(w + 1, "margin=", 7) ? 3 : 0;
        if (g_abWhat == 3) g_abMargin = atof(w + 8);
        if (g_abWhat == 1 && !g_gpuSide) g_abWhat = 0;
        if (g_abWhat) g_abSec = atof(b);
    }
    g_waitProbe = g_log && GetEnvironmentVariableA("IGDEXT_XELL_WAITS", b, sizeof(b)) > 0 && atoi(b);
    if (g_waitProbe) WaitProbeStart();
#endif
    if (GetEnvironmentVariableA("IGDEXT_XELL_HZ", b, sizeof(b)) > 0)
    {
        if (!_stricmp(b, "display")) g_hzDisplay = true;
        else if (atof(b) >= 20 && atof(b) <= 1000) g_pace.capHz = atof(b);
    }
    if (GetEnvironmentVariableA("IGDEXT_XELL_POLLS", b, sizeof(b)) > 0 && !atoi(b)) g_polls = false;
    // the same line as in ffx_xefg.log (the FSR routes)
    XLog("low latency (IGDEXT_XELL_CAP): %s; the game's questions to the swap chain answered %s%s",
         g_capAuto ? "auto, the game's frames are held back in xellSleep" : g_capUs ? "XeLL's fixed cap" : g_capBad ? "off (not off, auto[:ms] or 0..1000000 us)" : "off",
         g_capAuto && g_polls ? "as of the last Present (no wait)" : "by the swap chain", g_capAuto && !g_pace.chk.on ? "; the wait is not checked" : "");
    if (g_gpuSide)
        XLog("low latency: the GPU's side %s (IGDEXT_XELL_GPU)", g_gpuSide == 1 ? "sets the frames' start too" : "is measured only");
    if (g_capAuto && g_pace.chk.on)
        XLog("low latency: the wait is checked %s (IGDEXT_XELL_CHECK%s)",
             !g_gpuSide || g_xefgAsync ? "by taking it away now and then (no direct reading without IGDEXT_XELL_GPU, or with IGDEXT_XEFG_ASYNC)"
             : g_pace.chk.direct == 2 ? "by taking it away now and then, with its direct reading in the log next to it"
                                      : "by its direct reading of the GPU's side (taking it away now and then where there is none)",
             g_pace.chk.direct == 2 ? "=ab" : "");
#ifdef IGDEXT_DEBUG
    if (g_abSec) XLog("IGDEXT_XELL_AB: %s on and off in turn, %.0f s each", g_abWhat == 1 ? "the GPU's side" : g_abWhat == 2 ? "the time inside Present" : "the margin", g_abSec);
    if (g_pace.lateKeepMs != AutoPace::kLateKeepMs || g_pace.lateShare != 0.2)
        XLog("the time inside Present keeps %.2f ms over the floor for the lower %.0f %% of the Presents (IGDEXT_XELL_LATE_KEEP, _SHARE)", g_pace.lateKeepMs, g_pace.lateShare * 100);
#endif
    XLog("XellHook start in %s", exe);
    if (!StartModuleRefThread(XellThread)) XLog("XeLL hook thread not started (%lu)", GetLastError());
}
