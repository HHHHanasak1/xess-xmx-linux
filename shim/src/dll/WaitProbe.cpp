// WaitProbe.cpp - debug build only (IGDEXT_DEBUG), IGDEXT_XELL_WAITS=1 with IGDEXT_XELL_LOG and IGDEXT_XELL_GPU: what
// a game's threads wait for, to find where a frame is held when it is not in Present, in xellSleep or in the shim
// (Death Stranding 2 hands a frame's work to its queue only after the GPU has finished the frame before, 2026-12-16).
// Counted per thread and per fence, and written to the log every 100 frames:
//   - kernelbase's WaitForMultipleObjectsEx (WaitForSingleObject and the other variants end in it), SleepEx and
//     SwitchToThread: the calls and their time, and a thread's last wait of 1 ms or more before each frame's first
//     submission to the game's queue (GpuSide.cpp tells of that submission): how long before it the wait ended;
//   - ID3D12Fence::GetCompletedValue and SetEventOnCompletion of vkd3d-proton's fences (one virtual table, taken from
//     the fence of GpuSide.cpp): which thread asks which fence how often, and how long before a frame's first
//     submission a thread first saw the fence's newest value; ID3D12CommandQueue::Signal: on which queue a fence is
//     signalled;
//   - IDXGISwapChain2::SetMaximumFrameLatency, GetMaximumFrameLatency and GetFrameLatencyWaitableObject of XeSS-FG's
//     swap chain are named when the game calls them.
// A wait inside ntdll (a critical section, a condition variable, WaitOnAddress) is not seen. The hooks stay until
// the process ends.
#ifdef IGDEXT_DEBUG
#include "XellHook.h"
#include <d3d12.h>
#include <cstdint>
#include <cstring>

namespace
{
SRWLOCK g_wl = SRWLOCK_INIT;
LARGE_INTEGER g_wqpf;
inline LONG64 WQpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
inline double WMs(LONG64 from, LONG64 to) { return (double) (to - from) * 1000.0 / (double) g_wqpf.QuadPart; }

struct Rel
{
    uint32_t n; double sum, mn, mx;
    void Add(double v) { if (!n || v < mn) mn = v; if (!n || v > mx) mx = v; sum += v; ++n; }
};
struct ThreadStat
{
    DWORD tid; uint32_t waits, sleeps, gcv, seoc, yields, firsts;
    double waitMs, sleepMs, longestMs;
    LONG64 longEnd; double longMs; HANDLE longH;   // its last wait of 1 ms or more: when it ended, its length, its handle
    Rel before; double beforeLen; HANDLE beforeH;  // ... and how long before a frame's first submission that was
};
struct FenceStat
{
    void* fence; uint32_t gcv, seoc, signals; DWORD tidG, tidS, tidNew; HANDLE ev; uint64_t value, seen;
    void* queue; LONG64 seenAt; Rel before;
};
ThreadStat g_ts[96]; int g_nts;
FenceStat g_fs[64]; int g_nfs;
LONG64 g_prevFirst;   // the frame's first submission before this one
uint32_t g_frames;

ThreadStat* Thread(DWORD tid)   // with the lock held
{
    for (int i = 0; i < g_nts; ++i) if (g_ts[i].tid == tid) return &g_ts[i];
    if (g_nts >= 96) return nullptr;
    ThreadStat* t = &g_ts[g_nts++]; memset(t, 0, sizeof(*t)); t->tid = tid;
    return t;
}
FenceStat* Fence(void* f)
{
    for (int i = 0; i < g_nfs; ++i) if (g_fs[i].fence == f) return &g_fs[i];
    if (g_nfs >= 64) return nullptr;
    FenceStat* s = &g_fs[g_nfs++]; memset(s, 0, sizeof(*s)); s->fence = f;
    return s;
}
void Waited(HANDLE h, LONG64 t0, LONG64 t1)   // takes the lock
{
    const double ms = WMs(t0, t1);
    AcquireSRWLockExclusive(&g_wl);
    if (ThreadStat* t = Thread(GetCurrentThreadId()))
    {
        ++t->waits; t->waitMs += ms; if (ms > t->longestMs) t->longestMs = ms;
        if (ms >= 1.0) { t->longEnd = t1; t->longMs = ms; t->longH = h; }
    }
    ReleaseSRWLockExclusive(&g_wl);
}

typedef DWORD (WINAPI* PFN_Wfmo)(DWORD, const HANDLE*, BOOL, DWORD, BOOL);
typedef DWORD (WINAPI* PFN_SleepEx)(DWORD, BOOL);
typedef BOOL (WINAPI* PFN_Yield)();
PFN_Wfmo g_origWfmo; PFN_SleepEx g_origSleepEx; PFN_Yield g_origYield;

DWORD WINAPI Hook_Wfmo(DWORD count, const HANDLE* handles, BOOL all, DWORD timeout, BOOL alertable)
{
    const HANDLE h0 = count && handles ? handles[0] : nullptr;
    const LONG64 t0 = WQpc();
    const DWORD r = g_origWfmo(count, handles, all, timeout, alertable);
    if (timeout != 0) Waited(h0, t0, WQpc());
    return r;
}

DWORD WINAPI Hook_SleepEx(DWORD ms, BOOL alertable)
{
    const LONG64 t0 = WQpc();
    const DWORD r = g_origSleepEx(ms, alertable);
    const LONG64 t1 = WQpc();
    AcquireSRWLockExclusive(&g_wl);
    if (ThreadStat* t = Thread(GetCurrentThreadId()))
    {
        ++t->sleeps; t->sleepMs += WMs(t0, t1);
        if (WMs(t0, t1) >= 1.0) { t->longEnd = t1; t->longMs = WMs(t0, t1); t->longH = (HANDLE) (uintptr_t) 1; }   // 1: a sleep
    }
    ReleaseSRWLockExclusive(&g_wl);
    return r;
}

BOOL WINAPI Hook_Yield()
{
    AcquireSRWLockExclusive(&g_wl);
    if (ThreadStat* t = Thread(GetCurrentThreadId())) ++t->yields;
    ReleaseSRWLockExclusive(&g_wl);
    return g_origYield();
}

typedef UINT64 (STDMETHODCALLTYPE* PFN_Gcv)(ID3D12Fence*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_Seoc)(ID3D12Fence*, UINT64, HANDLE);
typedef HRESULT (STDMETHODCALLTYPE* PFN_QSignal)(ID3D12CommandQueue*, ID3D12Fence*, UINT64);
PFN_Gcv g_origGcv; PFN_Seoc g_origSeoc; PFN_QSignal g_origQSignal;
void* g_ownFence;

UINT64 STDMETHODCALLTYPE Hook_Gcv(ID3D12Fence* f)
{
    const UINT64 v = g_origGcv(f);
    if (f != g_ownFence)
    {
        const LONG64 now = WQpc();
        AcquireSRWLockExclusive(&g_wl);
        const DWORD tid = GetCurrentThreadId();
        if (FenceStat* s = Fence(f))
        {
            ++s->gcv; s->tidG = tid;
            if (v != s->seen) { s->seen = v; s->seenAt = now; s->tidNew = tid; }
        }
        if (ThreadStat* t = Thread(tid)) ++t->gcv;
        ReleaseSRWLockExclusive(&g_wl);
    }
    return v;
}

HRESULT STDMETHODCALLTYPE Hook_Seoc(ID3D12Fence* f, UINT64 value, HANDLE ev)
{
    if (f != g_ownFence)
    {
        AcquireSRWLockExclusive(&g_wl);
        const DWORD tid = GetCurrentThreadId();
        if (FenceStat* s = Fence(f)) { ++s->seoc; s->tidS = tid; s->ev = ev; s->value = value; }
        if (ThreadStat* t = Thread(tid)) ++t->seoc;
        ReleaseSRWLockExclusive(&g_wl);
    }
    if (ev || f == g_ownFence) return g_origSeoc(f, value, ev);
    // no event: the call itself waits until the fence has the value
    const LONG64 t0 = WQpc();
    const HRESULT hr = g_origSeoc(f, value, ev);
    Waited((HANDLE) f, t0, WQpc());
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_QSignal(ID3D12CommandQueue* q, ID3D12Fence* f, UINT64 value)
{
    if (f != g_ownFence)
    {
        AcquireSRWLockExclusive(&g_wl);
        if (FenceStat* s = Fence(f)) { ++s->signals; s->queue = q; }
        ReleaseSRWLockExclusive(&g_wl);
    }
    return g_origQSignal(q, f, value);
}

// a function of a Wine DLL that starts with the 8-byte hot-patch no-op: a jump to the hook goes there, the original
// runs from behind it (as XellHook.cpp's InputWatch)
bool HotPatch(const wchar_t* dll, const char* name, void* hook, void** orig)
{
    HMODULE m = GetModuleHandleW(dll);
    uint8_t* p = m ? (uint8_t*) GetProcAddress(m, name) : nullptr;
    static const uint8_t kHot[8] = { 0x48, 0x8d, 0xa4, 0x24, 0, 0, 0, 0 };   // lea rsp,[rsp+0]
    const intptr_t d = p ? (uint8_t*) hook - (p + 5) : 0;
    DWORD old;
    if (!p || memcmp(p, kHot, 8) != 0 || d > INT32_MAX || d < INT32_MIN || !SelfModule(GET_MODULE_HANDLE_EX_FLAG_PIN) ||
        !VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old))
    {
        XLog("waits: %ls!%s not watched (not there, no hot-patch start, or too far: first bytes %02x %02x %02x %02x)", dll, name,
             p ? p[0] : 0, p ? p[1] : 0, p ? p[2] : 0, p ? p[3] : 0);
        return false;
    }
    *orig = p + 8;
    InterlockedExchange64((volatile LONG64*) p, (LONG64) (0xE9ull | ((uint64_t) (uint32_t) (int32_t) d << 8) | (0x001F0Full << 40)));
    VirtualProtect(p, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 8);
    XLog("waits: %ls!%s watched", dll, name);
    return true;
}

// XeSS-FG's swap chain: the three frame latency calls of IDXGISwapChain2
typedef HRESULT (STDMETHODCALLTYPE* PFN_SetMfl)(void*, UINT);
typedef HRESULT (STDMETHODCALLTYPE* PFN_GetMfl)(void*, UINT*);
typedef HANDLE (STDMETHODCALLTYPE* PFN_GetWaitable)(void*);
PFN_SetMfl g_origSetMfl; PFN_GetMfl g_origGetMfl; PFN_GetWaitable g_origGetWaitable;
HRESULT STDMETHODCALLTYPE Hook_SetMfl(void* sc, UINT n)
{
    const HRESULT hr = g_origSetMfl(sc, n);
    XLog("waits: the game calls SetMaximumFrameLatency(%u) on XeSS-FG's swap chain -> %08lx (thread %lu)", n, (unsigned long) hr, GetCurrentThreadId());
    return hr;
}
HRESULT STDMETHODCALLTYPE Hook_GetMfl(void* sc, UINT* n)
{
    const HRESULT hr = g_origGetMfl(sc, n);
    static volatile LONG said;
    if (InterlockedIncrement(&said) <= 8) XLog("waits: the game calls GetMaximumFrameLatency on XeSS-FG's swap chain -> %08lx, %u", (unsigned long) hr, n ? *n : 0);
    return hr;
}
HANDLE STDMETHODCALLTYPE Hook_GetWaitable(void* sc)
{
    const HANDLE h = g_origGetWaitable(sc);
    XLog("waits: the game calls GetFrameLatencyWaitableObject on XeSS-FG's swap chain -> handle %p (thread %lu)", h, GetCurrentThreadId());
    return h;
}

bool PatchSlot(void** vt, int slot, void* hook, void** orig)
{
    DWORD old;
    if (!VirtualProtect(&vt[slot], sizeof(void*), PAGE_READWRITE, &old)) return false;
    *orig = vt[slot];
    InterlockedExchangePointer(&vt[slot], hook);
    VirtualProtect(&vt[slot], sizeof(void*), old, &old);
    return true;
}
}

void WaitProbeStart()
{
    QueryPerformanceFrequency(&g_wqpf);
    HotPatch(L"kernelbase.dll", "WaitForMultipleObjectsEx", (void*) Hook_Wfmo, (void**) &g_origWfmo);
    HotPatch(L"kernelbase.dll", "SleepEx", (void*) Hook_SleepEx, (void**) &g_origSleepEx);
    HotPatch(L"kernelbase.dll", "SwitchToThread", (void*) Hook_Yield, (void**) &g_origYield);
}

// from GpuSide.cpp, with its own fence and the game's queue: the virtual tables of vkd3d-proton's fences and queues
void WaitProbeFence(void* fence, void* queue)
{
    if (!fence || g_origGcv) return;
    g_ownFence = fence;
    void** vt = *(void***) fence;
    if (!SelfModule(GET_MODULE_HANDLE_EX_FLAG_PIN)) return;
    const bool a = PatchSlot(vt, 8, (void*) Hook_Gcv, (void**) &g_origGcv);
    const bool b = PatchSlot(vt, 9, (void*) Hook_Seoc, (void**) &g_origSeoc);
    const bool c = queue && PatchSlot(*(void***) queue, 14, (void*) Hook_QSignal, (void**) &g_origQSignal);
    XLog("waits: ID3D12Fence::GetCompletedValue %s, SetEventOnCompletion %s (virtual table %p), ID3D12CommandQueue::Signal %s", a ? "watched" : "NOT watched",
         b ? "watched" : "NOT watched", (void*) vt, c ? "watched" : "NOT watched");
}

// from XefgAnswers.cpp's ProxyHook, with the virtual table of XeSS-FG's swap chain writable
void WaitProbeSwapChain(void** vt)
{
    if (g_origGetWaitable) return;
    g_origSetMfl = (PFN_SetMfl) vt[31]; g_origGetMfl = (PFN_GetMfl) vt[32]; g_origGetWaitable = (PFN_GetWaitable) vt[33];
    InterlockedExchangePointer(&vt[31], (void*) Hook_SetMfl);
    InterlockedExchangePointer(&vt[32], (void*) Hook_GetMfl);
    InterlockedExchangePointer(&vt[33], (void*) Hook_GetWaitable);
    XLog("waits: XeSS-FG's swap chain: SetMaximumFrameLatency, GetMaximumFrameLatency, GetFrameLatencyWaitableObject watched");
}

// from GpuSide.cpp: a frame's first submission to the game's queue, just made by this thread. What each thread and
// each fence did last before it goes into the sums.
void WaitProbeFirst()
{
    const LONG64 now = WQpc();
    AcquireSRWLockExclusive(&g_wl);
    const DWORD tid = GetCurrentThreadId();
    if (ThreadStat* me = Thread(tid)) ++me->firsts;
    for (int i = 0; i < g_nts; ++i)
    {
        ThreadStat& t = g_ts[i];
        if (t.longEnd > g_prevFirst && t.longEnd <= now) { t.before.Add(WMs(t.longEnd, now)); t.beforeLen += t.longMs; t.beforeH = t.longH; }
    }
    for (int i = 0; i < g_nfs; ++i)
    {
        FenceStat& s = g_fs[i];
        if (s.seenAt > g_prevFirst && s.seenAt <= now) s.before.Add(WMs(s.seenAt, now));
    }
    g_prevFirst = now;
    ++g_frames;
    ReleaseSRWLockExclusive(&g_wl);
}

// every 100 frames, from the log path of xellSleep: the threads and the fences; all counts start again
void WaitProbeReport(int)
{
    static ThreadStat ts[96]; static FenceStat fs[64];
    AcquireSRWLockExclusive(&g_wl);
    const int nts = g_nts, nfs = g_nfs;
    const double f = g_frames > 0 ? g_frames : 1;
    memcpy(ts, g_ts, sizeof(ThreadStat) * nts); memcpy(fs, g_fs, sizeof(FenceStat) * nfs);
    // the counts start again; what each thread and fence did last stays
    for (int i = 0; i < g_nts; ++i)
    {
        ThreadStat& t = g_ts[i];
        t.waits = t.sleeps = t.gcv = t.seoc = t.yields = t.firsts = 0; t.waitMs = t.sleepMs = t.longestMs = t.beforeLen = 0; t.before = Rel{};
    }
    for (int i = 0; i < g_nfs; ++i) { FenceStat& s = g_fs[i]; s.gcv = s.seoc = s.signals = 0; s.before = Rel{}; }
    const uint32_t frames = g_frames;
    g_frames = 0;
    ReleaseSRWLockExclusive(&g_wl);
    static char text[24000];
    int o = 0;
    for (int i = 0; i < nts && o < (int) sizeof(text) - 700; ++i)
    {
        const ThreadStat& t = ts[i];
        // only threads with something a frame: a wait of 0.5 ms a frame, a call a frame, or the first submissions
        if (t.waitMs + t.sleepMs < 0.5 * f && t.gcv + t.seoc < 0.5 * f && t.yields < 4 * f && !t.firsts) continue;
        o += snprintf(text + o, sizeof(text) - o, "\nwaits: thread %lu: %.2f waits a frame, %.2f ms a frame (longest %.1f ms); %.2f sleeps, %.2f ms; %.1f yields; "
                      "%.2f GetCompletedValue, %.2f SetEventOnCompletion a frame; %u of the frames' first submissions", (unsigned long) t.tid, t.waits / f,
                      t.waitMs / f, t.longestMs, t.sleeps / f, t.sleepMs / f, t.yields / f, t.gcv / f, t.seoc / f, t.firsts);
        if (t.before.n)
            o += snprintf(text + o, sizeof(text) - o, "; its last wait of 1 ms or more before a frame's first submission ended %.2f ms before it (%.2f to %.2f, "
                          "%u frames), %.1f ms long, last on %p", t.before.sum / t.before.n, t.before.mn, t.before.mx, t.before.n, t.beforeLen / t.before.n, t.beforeH);
    }
    for (int i = 0; i < nfs && o < (int) sizeof(text) - 500; ++i)
    {
        const FenceStat& s = fs[i];
        if (s.gcv + s.seoc + s.signals < 0.3 * f) continue;
        o += snprintf(text + o, sizeof(text) - o, "\nwaits: fence %p: %.2f signals a frame (queue %p), %.2f GetCompletedValue a frame (last by thread %lu), %.2f "
                      "SetEventOnCompletion a frame (last by thread %lu, event %p, value %llu)", s.fence, s.signals / f, s.queue, s.gcv / f, (unsigned long) s.tidG,
                      s.seoc / f, (unsigned long) s.tidS, s.ev, (unsigned long long) s.value);
        if (s.before.n)
            o += snprintf(text + o, sizeof(text) - o, "; its newest value was first seen %.2f ms before a frame's first submission (%.2f to %.2f, %u frames, last "
                          "by thread %lu)", s.before.sum / s.before.n, s.before.mn, s.before.mx, s.before.n, (unsigned long) s.tidNew);
    }
    text[o] = 0;
    XLog("waits over %u frames (the thread of xellSleep is %lu, the last Present was by thread %lu, a frame's first submission by thread %lu)%s", frames,
         GetCurrentThreadId(), (unsigned long) g_lastPresentTid, (unsigned long) g_lastSubmitTid, text);
}
#endif
