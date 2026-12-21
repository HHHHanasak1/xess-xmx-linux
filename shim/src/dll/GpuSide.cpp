// GpuSide.cpp - the GPU's side of the frames of a game's own XeSS-FG, for the low latency of XellHook.cpp
// (IGDEXT_XELL_GPU, off unless set; AutoPace.h, "The GPU's side", says what the wait does with it).
//
// XeLL's frame reports, which the low latency's wait works from, end where the game's Present returns. They do not
// say when the GPU got to a frame's work: whether that work stood in the GPU's queue first (the frame could have
// started later), or the GPU idled until it came (it could not). The FSR routes measure that on the game's queue
// (ffxfg/ffx_xefg_lowlat.cpp, LatGpu and HookEcl); this is the same for a game that calls XeSS-FG itself:
//   - the queue is the one the game initializes XeSS-FG with (XefgHook.cpp);
//   - a fence of ours is signalled on it twice a frame, by the thread that presents: before the proxy's Present (the
//     GPU reaches it when it has finished the game's own work of the frame) and after it (XeSS-FG's work on that queue
//     included: the frame is finished there); a thread notes when the GPU reaches each value;
//   - ExecuteCommandLists of the D3D12 queues (one virtual table for all of vkd3d-proton's queues) notes the first
//     submission to that queue after a Present returned, the game's first work of its next frame, and the first one
//     that comes from libxess_fg.dll after a Present was called, XeSS-FG's work of the frame;
//   - one frame in kSampleEvery is sampled: the fence is signalled behind every one of its submissions too, so that
//     the frame's stamps say when each submission was made and when the GPU had finished it. A frame's later work can
//     be what the GPU waits for even where its first work stood in the queue (Wuthering Waves hands a frame's work
//     over in several submissions, 16 ms apart from the first to Present).
// Not with IGDEXT_XEFG_ASYNC (the proxy's Present on a thread of the shim) and not on a swap chain that the package's
// own frame generation DLL wraps, which measures for itself.
#include "XellHook.h"
#include "AutoPace.h"
#include <d3d12.h>
#include <cstdint>
#include <intrin.h>

namespace
{
typedef void (STDMETHODCALLTYPE* PFN_Ecl)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
PFN_Ecl g_origEcl;

enum { kFrames = 32, kSubs = GpuStamps::kSubs, kVals = 1024, kSampleEvery = 8 };
// one frame, by the count of the game's Presents; QPC ticks, 0 = not there (yet)
struct FrameTimes
{
    volatile LONG64 id;      // which frame the slot holds
    volatile LONG64 first;   // the game's first submission to the queue since the Present before returned
    volatile LONG64 presS;   // the proxy's Present was called
    volatile LONG64 fg;      // XeSS-FG's first submission to the queue since then
    volatile LONG64 presE;   // ... and returned
    volatile LONG64 valR;    // the fence's value behind what was on the queue when Present was called
    volatile LONG64 valD;    // ... and behind what was there when it returned
    volatile LONG nsub;      // a sampled frame: its submissions, when each was made and the fence's value behind it
    volatile LONG nall;      // ... and how many it made (more than kSubs: the last stamp stands for the rest)
    LONG64 subT[kSubs], subVal[kSubs];
};

SRWLOCK g_lock = SRWLOCK_INIT;            // the queue, the fence and the thread, against a new initialization
ID3D12CommandQueue* volatile g_queue;     // the game's queue; a reference is held
ID3D12Fence* g_fence;
HANDLE g_event, g_thread;
volatile LONG g_stop;
SRWLOCK g_sigLock = SRWLOCK_INIT;         // the fence's values in the order of their signals, and g_pend
volatile LONG64 g_val;                    // the last value signalled
volatile LONG64 g_valDone[kVals];         // when the GPU reached a value (QPC), by value % kVals ...
volatile LONG64 g_valOf[kVals];           // ... and which value that entry is of
struct { LONG n, all; LONG64 t[kSubs], val[kSubs]; } g_pend;   // a sampled frame's submissions since the Present before returned
volatile LONG g_sample;                   // the frame whose work is being submitted now is a sampled one
volatile LONG64 g_firstSubmit;            // the game's first submission since its last Present returned
volatile LONG64 g_frame;                  // the frame whose Present is under way or was the last
uint64_t g_read;                          // the newest frame GpuSideNext has handed out (the pacer's thread only)
volatile uintptr_t g_fgLo, g_fgHi;        // libxess_fg.dll's image
FrameTimes g_f[kFrames];
LARGE_INTEGER g_qpf;

inline LONG64 Qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
inline double Ms(LONG64 from, LONG64 to) { return (double) (to - from) * 1000.0 / (double) g_qpf.QuadPart; }

// the next value of the fence, signalled behind what is on the queue now; 0: not signalled. With g_sigLock held.
LONG64 SignalNext(ID3D12CommandQueue* q)
{
    const LONG64 v = g_val + 1;
    if (FAILED(q->Signal(g_fence, (UINT64) v))) return 0;
    InterlockedExchange64(&g_val, v);
    SetEvent(g_event);
    return v;
}

// when the GPU reached a value; 0: not yet (or the value is too old to be known)
inline LONG64 DoneOf(LONG64 v)
{
    if (v <= 0) return 0;
    const LONG64 at = g_valDone[v % kVals];
    return g_valOf[v % kVals] == v ? at : 0;
}

void STDMETHODCALLTYPE Hook_Ecl(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists)
{
    const bool mine = q == g_queue;
    const DWORD presentTid = g_presentTid;
    bool presenting = mine && presentTid == GetCurrentThreadId();
    if (mine)
    {
        const uintptr_t ret = (uintptr_t) _ReturnAddress();
        if (ret >= g_fgLo && ret < g_fgHi)
        {
            if (presentTid) presenting = true;   // XeSS-FG's, from whichever thread, while the game is in Present: this frame's
            // XeSS-FG's own work: the first since the game called Present (it is submitted inside that call)
            FrameTimes& f = g_f[g_frame % kFrames];
            if (!f.fg) InterlockedCompareExchange64(&f.fg, Qpc(), 0);
        }
        else if (!g_firstSubmit && !presenting)
        {
#ifdef IGDEXT_DEBUG
            if (InterlockedCompareExchange64(&g_firstSubmit, Qpc(), 0) == 0)
            {
                g_lastSubmitTid = GetCurrentThreadId();
                if (g_waitProbe) WaitProbeFirst();
            }
#else
            InterlockedCompareExchange64(&g_firstSubmit, Qpc(), 0);
#endif
        }
    }
    g_origEcl(q, n, lists);
    // a sampled frame: a value of the fence behind this submission. Inside Present (XeSS-FG's submissions) it belongs
    // to the frame that is being presented, otherwise to the next one
    if (mine && g_sample && TryAcquireSRWLockShared(&g_lock))
    {
        if (q == g_queue && g_fence)
        {
            AcquireSRWLockExclusive(&g_sigLock);
            // more submissions than stamps: the last stamp stands for all from there on (made when the first of them
            // was, finished when the last of them is)
            const LONG64 t = Qpc();
            if (const LONG64 v = SignalNext(q))
            {
                if (presenting)
                {
                    FrameTimes& f = g_f[g_frame % kFrames];
                    const LONG k = f.nsub;
                    if (k < kSubs) { f.subT[k] = t; f.subVal[k] = v; f.nsub = k + 1; }
                    else f.subVal[kSubs - 1] = v;
                    ++f.nall;
                }
                else
                {
                    if (g_pend.n < kSubs) { g_pend.t[g_pend.n] = t; g_pend.val[g_pend.n] = v; ++g_pend.n; }
                    else g_pend.val[kSubs - 1] = v;
                    ++g_pend.all;
                }
            }
            ReleaseSRWLockExclusive(&g_sigLock);
        }
        ReleaseSRWLockShared(&g_lock);
    }
}

// Notes when the GPU reaches each value. It touches the fence, the event and the values' table only.
DWORD WINAPI WatchThread(void*)
{
    uint64_t done = 0;
    while (!g_stop)
    {
        const uint64_t last = (uint64_t) g_val;
        if (done >= last) { WaitForSingleObject(g_event, 200); continue; }   // a new signal, or stop
        if (g_fence->GetCompletedValue() <= done)
        {
            g_fence->SetEventOnCompletion(done + 1, g_event);
            WaitForSingleObject(g_event, 200);
            if (g_stop) break;
        }
        const uint64_t reached = g_fence->GetCompletedValue();
        if (reached == UINT64_MAX) break;   // the device is gone
        const LONG64 now = Qpc();
        for (uint64_t v = done + 1; v <= reached && v <= last; ++v)
        {
            g_valDone[v % kVals] = now;
            g_valOf[v % kVals] = (LONG64) v;
        }
        done = std::max(done, std::min(reached, last));
    }
    return 0;
}

// with the lock held exclusively
void Stop()
{
    if (g_thread)
    {
        InterlockedExchange(&g_stop, 1);
        SetEvent(g_event);
        const bool ended = WaitForSingleObject(g_thread, 2000) == WAIT_OBJECT_0;   // its waits are 200 ms at most
        CloseHandle(g_thread);
        g_thread = nullptr;
        if (!ended) { g_fence = nullptr; g_event = nullptr; }   // it still uses them: they stay
    }
    if (g_fence)
    {
        // a completion the thread asked for may still be pending on the event: let the last value land first
        const uint64_t last = (uint64_t) g_val;
        if (g_event && g_fence->GetCompletedValue() < last)
        {
            g_fence->SetEventOnCompletion(last, g_event);
            WaitForSingleObject(g_event, 500);
        }
        g_fence->Release();
        g_fence = nullptr;
    }
    if (g_event) { CloseHandle(g_event); g_event = nullptr; }
    if (ID3D12CommandQueue* q = g_queue) { g_queue = nullptr; q->Release(); }
    InterlockedExchange(&g_stop, 0);
    InterlockedExchange(&g_sample, 0);
    InterlockedExchange64(&g_val, 0);
    InterlockedExchange64(&g_frame, 0);
    InterlockedExchange64(&g_firstSubmit, 0);
    g_pend.n = g_pend.all = 0;
    for (FrameTimes& f : g_f) f.id = 0;
    for (volatile LONG64& v : g_valOf) v = 0;
}

bool HookEclVt(ID3D12CommandQueue* queue)
{
    if (g_origEcl) return true;
    void** vt = *(void***) queue;
    DWORD old;
    if (!SelfModule(GET_MODULE_HANDLE_EX_FLAG_PIN) || !VirtualProtect(&vt[10], sizeof(void*), PAGE_READWRITE, &old)) return false;
    g_origEcl = (PFN_Ecl) vt[10];   // before the hook is live
    InterlockedExchangePointer(&vt[10], (void*) Hook_Ecl);
    VirtualProtect(&vt[10], sizeof(void*), old, &old);
    return true;
}

// the clock of XeLL's reports: ns of the performance counter (as XellHook.cpp's NowNs)
uint64_t Ns(LONG64 t)
{
    return t ? (uint64_t) (t / g_qpf.QuadPart) * 1000000000ull + (uint64_t) (t % g_qpf.QuadPart) * 1000000000ull / (uint64_t) g_qpf.QuadPart : 0ull;
}
}

void GpuSideQueue(void* queue)
{
    if (!g_gpuSide || !queue) return;
    ID3D12CommandQueue* q = (ID3D12CommandQueue*) queue;
    AcquireSRWLockExclusive(&g_lock);
    if (q != g_queue)
    {
        Stop();
        QueryPerformanceFrequency(&g_qpf);
        ID3D12Device* dev = nullptr;
        const char* why = nullptr;
        if (FAILED(q->GetDevice(__uuidof(ID3D12Device), (void**) &dev)) || !dev) why = "no device";
        else if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**) &g_fence))) why = "no fence";
        else if (!(g_event = CreateEventA(nullptr, FALSE, FALSE, nullptr))) why = "no event";
        else if (!HookEclVt(q)) why = "ExecuteCommandLists not hooked";
        else if (!(g_thread = CreateThread(nullptr, 0, WatchThread, nullptr, CREATE_SUSPENDED, nullptr))) why = "no thread";
        if (dev) dev->Release();
        if (why)
        {
            XLog("low latency: the GPU's side is not watched (%s): the wait is as without IGDEXT_XELL_GPU", why);
            Stop();
        }
        else
        {
            q->AddRef();
            g_queue = q;
            SetThreadPriority(g_thread, THREAD_PRIORITY_HIGHEST);
            ResumeThread(g_thread);
#ifdef IGDEXT_DEBUG
            if (g_waitProbe) WaitProbeFence(g_fence, q);
#endif
            XLog("low latency: the GPU's side is watched on the game's queue %p (IGDEXT_XELL_GPU=%s)", queue, g_gpuSide == 1 ? "1" : "log");
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void GpuSidePresentBegin()
{
    if (!TryAcquireSRWLockShared(&g_lock)) return;
    if (ID3D12CommandQueue* q = g_queue)
    {
        if (HMODULE fg = GetModuleHandleW(L"libxess_fg.dll"))
        {
            const auto* nt = (const IMAGE_NT_HEADERS*) ((const uint8_t*) fg + ((const IMAGE_DOS_HEADER*) fg)->e_lfanew);
            g_fgLo = (uintptr_t) fg; g_fgHi = (uintptr_t) fg + nt->OptionalHeader.SizeOfImage;
        }
        const LONG64 k = g_frame + 1;
        FrameTimes& f = g_f[k % kFrames];
        f.id = 0;
        f.first = InterlockedExchange64(&g_firstSubmit, 0);
        f.fg = f.presE = f.valR = f.valD = 0;
        f.nsub = f.nall = 0;
        f.presS = Qpc();
        AcquireSRWLockExclusive(&g_sigLock);
        // a sampled frame's submissions so far are the game's own work of this frame
        for (LONG i = 0; i < g_pend.n; ++i) { f.subT[i] = g_pend.t[i]; f.subVal[i] = g_pend.val[i]; }
        f.nsub = g_pend.n; f.nall = g_pend.all;
        g_pend.n = g_pend.all = 0;
        f.valR = SignalNext(q);
        ReleaseSRWLockExclusive(&g_sigLock);
        f.id = k;
        InterlockedExchange64(&g_frame, k);
    }
    ReleaseSRWLockShared(&g_lock);
}

void GpuSidePresentEnd(bool ok)
{
    if (!TryAcquireSRWLockShared(&g_lock)) return;
    ID3D12CommandQueue* q = g_queue;
    const LONG64 k = g_frame;
    FrameTimes& f = g_f[k % kFrames];
    if (q && k > 0 && f.id == k && f.valR && !f.presE)
    {
        f.presE = Qpc();
        if (!ok) f.id = 0;   // not a frame
        // the game's next submission is its next frame's first; what came during the Present was this frame's
        InterlockedExchange64(&g_firstSubmit, 0);
        AcquireSRWLockExclusive(&g_sigLock);
        f.valD = SignalNext(q);
        g_pend.n = g_pend.all = 0;
        InterlockedExchange(&g_sample, (k + 1) % kSampleEvery == 0);
        ReleaseSRWLockExclusive(&g_sigLock);
    }
    ReleaseSRWLockShared(&g_lock);
}

bool GpuSideNext(GpuSideFrame* out)
{
    if (!g_queue) return false;
    const uint64_t newest = (uint64_t) g_frame;
    if (g_read > newest) g_read = 0;                               // a new queue
    if (newest > g_read + kFrames / 2) g_read = newest - kFrames / 2;   // frames that never finished, or a pacer that was away
    while (g_read < newest)
    {
        const uint64_t k = g_read + 1;
        const FrameTimes& a = g_f[k % kFrames];
        const FrameTimes& p = g_f[(k - 1) % kFrames];
        if ((uint64_t) a.id != k) { g_read = k; continue; }            // a failed Present
        const LONG64 doneD = DoneOf(a.valD), doneR = DoneOf(a.valR), presE = a.presE, presS = a.presS;
        if (!doneD || !doneR || !presE) return false;                   // not finished yet: later
        g_read = k;
        const LONG64 prevDone = (uint64_t) p.id == k - 1 ? DoneOf(p.valD) : 0;
        if (!prevDone) continue;                                       // the first frame
        const LONG64 first = a.first ? (LONG64) a.first : presS;
        const LONG64 fg = a.fg ? (LONG64) a.fg : presS;
        out->start = Ms(first, prevDone);
        out->end = Ms(fg, doneR);
        out->gpu = Ms(std::max(first, prevDone), doneD);
        out->after = Ms(presE, doneD);
        out->turn = Ms(doneR, presE);
        return true;
    }
    return false;
}

int GpuSideStamps(GpuStamps* out, int max)
{
    if (!g_queue || !g_qpf.QuadPart || max <= 0) return 0;
    const uint64_t newest = (uint64_t) g_frame;
    int n = 0;
    for (uint64_t k = newest >= (uint64_t) max ? newest - max + 1 : 1; k <= newest && n < max; ++k)
    {
        const FrameTimes& f = g_f[k % kFrames];
        const LONG64 presE = f.presE;
        // a gap: only the frames in a row behind it. The newest Present may be under way (presE 0): it comes along, and
        // the frames before it stay (AutoPace::GpuFrames leaves it out)
        if ((uint64_t) f.id != k || (!presE && k != newest)) { n = 0; continue; }
        GpuStamps& o = out[n++];
        o.first = Ns(f.first); o.presS = Ns(f.presS); o.fg = Ns(f.fg); o.presE = Ns(presE);
        o.doneR = Ns(DoneOf(f.valR)); o.doneD = Ns(DoneOf(f.valD));
        const LONG ns = f.nsub;
        o.nsub = (uint32_t) (ns < 0 ? 0 : ns > kSubs ? kSubs : ns);
        o.nall = (uint32_t) f.nall;
        for (uint32_t i = 0; i < o.nsub; ++i) { o.subT[i] = Ns(f.subT[i]); o.subDone[i] = Ns(DoneOf(f.subVal[i])); }
    }
    return n;
}

#ifdef IGDEXT_DEBUG
// IGDEXT_XELL_LOG=2: the last frames' stamps in ns on the clock of XeLL's reports (ReportsDump, XellHook.cpp), one
// line a frame: gpu <frame> first presS fg presE doneR doneD (0 = not there), and for a sampled frame its submissions:
// sub <frame> <made> <done> ...
void GpuSideDump(uint64_t nowNs)
{
    if (!g_queue || !g_qpf.QuadPart) return;
    static char text[kFrames * 160 + 8 * (kSubs * 44 + 32) + 8];
    int o = 0;
    const uint64_t newest = (uint64_t) g_frame;
    for (uint64_t k = newest > kFrames - 2 ? newest - (kFrames - 2) : 1; k <= newest; ++k)
    {
        const FrameTimes& f = g_f[k % kFrames];
        if ((uint64_t) f.id != k) continue;
        o += snprintf(text + o, sizeof(text) - o, "\ngpu %llu %llu %llu %llu %llu %llu %llu", (unsigned long long) k, (unsigned long long) Ns(f.first),
                      (unsigned long long) Ns(f.presS), (unsigned long long) Ns(f.fg), (unsigned long long) Ns(f.presE),
                      (unsigned long long) Ns(DoneOf(f.valR)), (unsigned long long) Ns(DoneOf(f.valD)));
        const LONG ns = f.nsub;
        if (ns > 0 && o < (int) sizeof(text) - (kSubs * 44 + 32))
        {
            o += snprintf(text + o, sizeof(text) - o, "\nsub %llu", (unsigned long long) k);
            for (LONG i = 0; i < ns && i < kSubs; ++i)
                o += snprintf(text + o, sizeof(text) - o, " %llu %llu", (unsigned long long) Ns(f.subT[i]), (unsigned long long) Ns(DoneOf(f.subVal[i])));
        }
    }
    text[o] = 0;
    XLog("the GPU's side at %llu ns; per line: gpu <Present #> first presS fg presE doneR doneD (ns); sub <Present #> made done ... (a sampled frame's submissions)%s",
         (unsigned long long) nowNs, text);
}
#endif
