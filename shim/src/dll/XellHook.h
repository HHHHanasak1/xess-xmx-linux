// XellHook.h - what the source files of the shim's hooks on libxell.dll and libxess_fg.dll share:
//   XellHook.cpp      libxell.dll: the frame cap fix, the low latency's wait (AutoPaceWait), IGDEXT_XELL_LOG; the
//                     environment variables are listed at its top
//   XefgAnswers.cpp   a game's questions to XeSS-FG's swap chain, answered as of its last Present (IGDEXT_XELL_POLLS)
//   XefgHook.cpp      libxess_fg.dll: IGDEXT_XEFG_LOG, XESS_FG above 4x, frame generation on / off for the low latency,
//                     the images and the frame latency of vkd3d-proton's swap chain under XeSS-FG (FgLatency.h)
//   XefgInputs.cpp    the motion vectors and the depth a game hands XeSS-FG: IGDEXT_XEFG_FIX_MV, IGDEXT_XEFG_DUMP
//   HookUtil.cpp      what the hooks are put in with: PatchThunk, the wait for a library the game loads later, the
//                     thread that keeps this module mapped meanwhile
// State that several of these files use is defined here, as C++17 inline variables (one for the DLL); what one file
// alone uses is static, or in an unnamed namespace, in that file.
#pragma once
#include "Stdafx.h"
#include "Trace.h"

// IGDEXT_XELL_LOG=1: lines for C:\igdext_xell.log
inline bool g_log = false;
static void XLog(const char* fmt, ...)
{
    if (!g_log) return;
    va_list ap; va_start(ap, fmt); AppendLogLine("C:\\igdext_xell.log", fmt, ap); va_end(ap);
}
// IGDEXT_XEFG_LOG=1: lines for C:\igdext_xefg.log
inline bool g_fgLog = false;
static void FLog(const char* fmt, ...)
{
    if (!g_fgLog) return;
    va_list ap; va_start(ap, fmt); AppendLogLine("C:\\igdext_xefg.log", fmt, ap); va_end(ap);
}

// The low latency's switches, set by StartXellHook (XellHook.cpp) before any hook is in: IGDEXT_XELL_CAP is auto
// (the default), not off or a fixed cap
inline bool g_capAuto = true;
inline bool g_polls = true;   // IGDEXT_XELL_POLLS=0: the swap chain answers the game itself
inline bool g_xefgAsync = false;   // IGDEXT_XEFG_ASYNC=1: XeSS-FG's Present on a thread of the shim (XefgAnswers.cpp)
// Whether frame generation is on, from two places: XeLL's xellSetFgEnabled (g_mfg; missed when a game enables frame
// generation before XellThread's hooks are in, 200 ms after the library maps) and XeSS-FG's own switch
// xefgSwapChainSetEnabled (Hook_XefgSetEnabled). The newer call of the two decides (Wuthering Waves switches frame
// generation off in its menu through XeLL only, CONTROL Resonant's FSR route through XeSS-FG only). Neither seen = off: a game
// that loads libxess_fg.dll but keeps frame generation off never calls either.
inline volatile LONG g_fgState = -1;   // -1 not seen, 0 off, 1 on: the newer of the two calls
// Generated frames a rendered frame, as XeSS-FG last told the driver before a frame's first Present
// (_INTC_D3D12_SetNumGeneratedFrames, XellDriver.cpp); 0: not told yet. The low latency's wait reads it (AutoPace.h).
inline volatile LONG g_xefgGenFrames = 0;
inline volatile const char* g_fgSource = "not seen";

// Up to four pointers, added and removed with compare-exchange and looked up without a lock (on every xellSleep, on
// every call of the swap chain's methods): the XeLL contexts and the swap chains that the package's own frame
// generation DLL tells the shim to leave to it (IgdextXellExternalPacing, IgdextXefgProxyOwned).
struct PtrSlots
{
    void* volatile p[4];
    bool Has(void* x) const
    {
        for (int i = 0; i < 4; ++i) if (p[i] == x) return true;
        return false;
    }
    int Add(void* x)   // 1: added, 0: was there already, -1: no free slot
    {
        if (Has(x)) return 0;
        for (int i = 0; i < 4; ++i) if (InterlockedCompareExchangePointer(&p[i], x, nullptr) == nullptr) return 1;
        return -1;
    }
    bool Remove(void* x)
    {
        for (int i = 0; i < 4; ++i) if (InterlockedCompareExchangePointer(&p[i], nullptr, x) == x) return true;
        return false;
    }
};

// this module; flags as for GetModuleHandleExW (0 takes a reference, GET_MODULE_HANDLE_EX_FLAG_PIN keeps it loaded until
// the process exits, GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT neither)
static HMODULE SelfModule(DWORD flags)
{
    HMODULE self = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | flags, (LPCWSTR) &SelfModule, &self) ? self : nullptr;
}

// XefgInputs.cpp: the motion vectors and the depth on their way from a game to XeSS-FG (off unless one of the two is set)
struct XefgFrameConstants { float view[16], proj[16], jitterX, jitterY, mvScaleX, mvScaleY; uint32_t reset; float renderTime; };
struct XefgResData { uint32_t type, validity, baseX, baseY, w, h; ID3D12Resource* res; uint32_t state; };
inline bool g_xefgFixMv = false;        // IGDEXT_XEFG_FIX_MV=1
inline bool g_xefgDump = false;         // IGDEXT_XEFG_DUMP=1, debug build only
inline bool XefgInputsOn() { return g_xefgFixMv || g_xefgDump; }
void XefgInputsInit(void* queue, uint32_t flags);
void XefgInputsConstants(uint32_t id, const XefgFrameConstants& c);
bool XefgInputsTag(void* cl, uint32_t id, const XefgResData& d, XefgResData* mine);
void XefgInputsPresentId(uint32_t id);
void XefgInputsPresent();
void XefgLogConstants(const char* what, uint32_t id, const XefgFrameConstants& c);   // XefgHook.cpp

// XefgAnswers.cpp: a game's questions to XeSS-FG's swap chain
inline void** volatile g_scVt;          // the virtual table the hooks are in
inline volatile DWORD g_presentTid;     // the thread inside the proxy's Present (0: none)
void ProxyHook(IUnknown* unk);

// GpuSide.cpp: the GPU's side of the frames of a game's own XeSS-FG (IGDEXT_XELL_GPU, off unless set): when the GPU
// has finished a frame's work on the game's queue, and when the next work reached that queue
inline int g_gpuSide = 0;               // 0 off, 1 the low latency's wait follows it, 2 measured and logged only
void GpuSideQueue(void* queue);         // XeSS-FG is initialized with this D3D12 queue (the game's)
void GpuSidePresentBegin();             // the game's thread enters the proxy's Present (g_presentTid is set) ...
void GpuSidePresentEnd(bool ok);        // ... and is back from it
// One finished frame, times in ms. start: its first work reached the queue this long before the GPU had finished the
// frame before (negative: after it, the GPU idled). end: XeSS-FG's work of the frame (its first submission inside
// Present) reached the queue this long before the GPU had finished the game's own work of the frame (negative: after).
// gpu: the GPU's time for the frame, from its first work or from when the GPU got free for it. after: the end of its
// Present -> the GPU has finished it. turn: the GPU had finished the game's own work this long before the Present
// returned (negative: after).
struct GpuSideFrame { double start, end, gpu, after, turn; };
bool GpuSideNext(GpuSideFrame* f);      // the next finished frame, each once, oldest first; false: none
struct GpuStamps;                       // AutoPace.h
int GpuSideStamps(GpuStamps* out, int max);   // the newest Presents with their stamps as they are now, oldest first
#ifdef IGDEXT_DEBUG
void GpuSideDump(uint64_t nowNs);       // IGDEXT_XELL_LOG=2: the last frames' time stamps as they are
// WaitProbe.cpp: what the game's threads wait for (IGDEXT_XELL_WAITS=1 with IGDEXT_XELL_LOG)
inline bool g_waitProbe = false;
inline volatile DWORD g_lastPresentTid, g_lastSubmitTid;   // who called Present last, and who made a frame's first submission
void WaitProbeStart();
void WaitProbeFence(void* fence, void* queue);   // a fence and a queue of vkd3d-proton's, for their virtual tables (GpuSide.cpp's)
void WaitProbeFirst();                  // a frame's first submission to the game's queue was just made, by this thread
void WaitProbeSwapChain(void** vt);     // the virtual table of XeSS-FG's swap chain, writable (ProxyHook)
void WaitProbeReport(int frames);
#endif

// HookUtil.cpp
bool PatchThunk(void* thunk, void* hook, void** orig, const char* name);
enum { WATCH_XELL = 0, WATCH_XEFG = 1, WATCH_COUNT = 2 };
const DWORD kWatchTotalMs = 600000;   // 10 minutes, as the polling loops before (6000 x 100 ms, 60000 x 10 ms)
HANDLE WatchStart(int which);
void WatchStop();
bool WatchWait(HANDLE ev, ULONGLONG deadline, DWORD pollMs);
bool StartModuleRefThread(LPTHREAD_START_ROUTINE body);
