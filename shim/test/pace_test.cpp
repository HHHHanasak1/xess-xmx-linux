// pace_test.cpp - the low latency's wait for a game's own XeSS-FG (shim/src/dll/AutoPace.h) and the check of that
// wait (common/lowlat_check.h) against a simulated game. No GPU, no game, nothing of Windows: it also builds with
// gcc (g++ -std=c++17 -O2 pace_test.cpp). Build and run: shim\test\build.bat (CI runs it in the job "shim").
//
// The simulated game (struct Game) is what the logs of Wuthering Waves with XeSS-FG 4x show (docs/dev/how-it-works.md,
// section 7): a game thread that needs its CPU time and a little more in most frames, a render thread that takes a
// frame when the Present of the frame before has returned (or when the frame is ready, if that is later), a stage
// from there to the Present return that takes one frame time with some spread, and the engine's own limit on how far
// the game thread runs ahead, which is what the state without a wait looks like: a whole frame queued in front of
// the render thread. A frame that comes late costs frame time beyond what the GPU's unfinished work absorbs.
//
// What is tested:
//   1. The arithmetic of main 37f1de3 (XellHook.cpp's AutoPaceWait as it was, copied below as OldPace with the
//      clock, the reports and the sleep replaced by the simulated ones) and AutoPace with its rule for the pacer's
//      own queue off and the check's members as they are made give the same wait for every frame and the same log
//      lines, on eight games. So moving the arithmetic into the header changed nothing.
//      With -DPACE_TEST_BEFORE only OldPace is built, against the lowlat_check.h named with -I: built once with
//      the header of 37f1de3 and once with this tree's, the two programs must print the same (the check's members as
//      they are made change nothing).
//   2. The night of 2026-12-08: with the check's old cut and the old CPU term, a wait that costs 0.6 - 0.9 ms is cut
//      by more than half, and then the lowest simulation -> render submit climbs until the wait is gone and the
//      latency is that of the state without a wait. With the cut by the cost and the new CPU term the cut is 1 - 3 ms,
//      the wait is kept and the latency is that much higher. The old cut with the new CPU term stays where the cut
//      put it. A margin (IGDEXT_XELL_CAP=auto:<ms>) beyond the prediction's spread runs away with the old term and
//      holds with the new one.
//   3. What else the check's new members are for: no cut where the wait costs nothing (by day; with vkd3d-proton's
//      default frame latency, where Present absorbs a late frame), the ceiling for all cuts, a wait that gets longer
//      again only at the regular checks and is checked soon after, and the check that comes early when the frame
//      time has moved (but not at every change of a game that goes back and forth between two scenes).
//   4. A margin (IGDEXT_XELL_CAP=auto:<ms>) is there in every frame once the CPU term is known, in a game whose
//      simulation times are those of 1200 real frames: the lowest of 64 such frames falls now and then by itself,
//      and the margin was held back again after every fall.
//   5. The time inside Present (lateMs): a game whose render thread calls Present before XeSS-FG lets it return
//      (Game::work) starts its frames later by most of that time, at the same frame time and with that much less
//      latency; a scene whose render thread needs the whole frame takes it back before the GPU runs dry; and a game
//      whose reports have no present start (all the games above) waits exactly as before.
//   6. The display's rate (capHz): no more images than the display has refreshes.
//   7. The GPU's side (gpuMoreMs): a game whose work stands in the GPU's queue (Game::gpu; three submissions a
//      frame, the first of them light) starts its frames later by a good part of that time, at the same frame time
//      and without the GPU waiting for work in the middle of a frame, and the check keeps the wait by the latency to
//      "the GPU has finished the frame"; a game whose work reaches an idle GPU, and the measuring mode, wait exactly
//      as without; a scene in which the queue goes gets no later start; and where the later start costs frame time
//      that the stamps do not show (Game::hidden), the check takes the rule away and leaves the wait as it was.
//      These run with IGDEXT_XELL_CHECK=ab (the check that takes the wait away, as it was), which changes no wait.
//   8. The check's direct reading (the default where the GPU's side is watched): the rule for one frame on pieces made
//      by hand (lowlat::Attribute, FromHold); the verdicts on readings made by hand (a settling start, one odd frame,
//      frames left out, the display, a cut that grows back, sampled frames, readings that stop); and the simulated
//      game: (1) a wait too long before the frame's first work is cut, (2) a wait that is right is kept with its
//      wait as gain, (3) a cutscene held by XeLL's interval or the game's own limit changes nothing, (4) CPU-bound
//      frames are left out, (5) where the display paces the frames there is no verdict, (6) the cost between the
//      submissions of sampled frames is seen and cut, (7) scenes that change bring no verdict, one that makes the
//      wait too long a cut; =ab waits as the check alone, and the direct reading hands over to that check and back.
//   9. What the deck runs of the direct reading showed (2026-12-18), with their figures: frame times that vary by 1.9 ms
//      from frame to frame give few windows "the frame time is changing", a step still gives one; a cost of 0.6 % with
//      CONTROL Resonant's spread is not cut in 30 minutes, one of 1.5 % or 2 % is; where no reading comes, a wait that
//      the check that takes it away reads as 1 % is not cut at kAbCost (it was at 1 %), one of 3 % is; a game whose
//      xellSleep comes while the Present before is under way (Death Stranding 2 at 4x) gets the direct reading within
//      seconds (the stamps as GpuSide.cpp gave them before: not in 250 s); readings that come in B1 take over at once;
//      a frame limit that begins, with the wait following it, brings no doubt and no cut (the wait is moving), nor one
//      that holds on an FSR route, where a few frames of each window stand in front of their Present (displayStood).
//   With -DPACE_TEST_BEFORE (1. only) the simulated game makes GPU stamps that OldPace takes none of.
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef PACE_TEST_BEFORE
#include "lowlat_check.h"   // the one to test, from the folder named with -I
#pragma pack(push, 8)
struct XellFrameReport { uint32_t id; uint64_t simS, simE, rsS, rsE, prS, prE, r1, r2, r3, r4, r5; };
#pragma pack(pop)
// AutoPace.h's: the simulated game makes them, OldPace takes none
struct GpuStamps { enum { kSubs = 24 }; uint64_t first, presS, fg, presE, doneR, doneD; uint32_t nsub, nall; uint64_t subT[kSubs], subDone[kSubs]; };
#else
#include "../src/dll/AutoPace.h"
#endif

// ---------------------------------------------------------------------------------------------------------------
// The log of a run

static std::vector<std::string>* g_log = nullptr;
static double g_logAt = 0;   // the simulated time of the line (s)
static void Log(const char* fmt, ...)
{
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    char line[1100];
    snprintf(line, sizeof(line), "%8.2f s  %s", g_logAt, b);
    if (g_log) g_log->push_back(line);
}

// ---------------------------------------------------------------------------------------------------------------
// The simulated game

struct Rng
{
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
    double Uniform()   // (0, 1)
    {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        return ((s >> 11) + 0.5) / 9007199254740992.0;
    }
    double Normal() { return std::sqrt(-2.0 * std::log(Uniform())) * std::cos(6.283185307179586 * Uniform()); }
    double Exp(double mean) { return -mean * std::log(Uniform()); }
};

struct Game
{
    // what the game is like (ms)
    double cpu = 10.9;       // game thread: simulation start -> the frame is ready for the render thread, the fastest frame
    double jitter = 1.5;     // ... and what a frame needs more than that, on average (many frames little, some a lot)
    double render = 11.0;    // the render thread's own time for a frame: the engine lets the game thread begin frame F
                             // when the render thread is done with frame F - 2
    double stage = 25.1;     // render submit start -> Present returned, while frames are not late: the frame time
    double spread = 1.1;     // ... and its spread, the error of the pacer's prediction
    double absorb = 0.5;     // lateness of a frame that costs nothing: the GPU still has the frame before to finish.
                             // With vkd3d-proton's default frame latency Present waits for the GPU and absorbs more
    double waitCost = 0;     // (only for the test of the ceiling) a frame that waited at all takes this much longer
    // (only for the test of the time inside Present) work > 0: the render thread calls Present `work` after it took
    // the frame, give or take `workSpread`, and the call returns when XeSS-FG has presented the frame before, one
    // `stage` after the return before it: the GPU's clock. A call that comes later than that returns at once; the
    // GPU runs dry, and its clock moves, only when the call comes more than `slack` late. `own`: what the call
    // takes when it does not stand (XeSS-FG's own work in it).
    double work = 0, workSpread = 2.0, slack = 4.0, own = 0;
    const float* table = nullptr; int tableN = 0;   // (only for the test of the margin) the game thread's time for frame
                                                    // after frame as a game had it, in place of cpu and jitter
    // (only for the test of the GPU's side) gpu > 0: the GPU needs `gpu` for the game's own work of a frame and
    // `fgGpu` for XeSS-FG's, one frame after the other, and XeSS-FG lets the Present of a frame return `relAfter` after
    // the GPU has finished the frame before. The render thread hands the frame's first work to the queue `submit`
    // after it took the frame and calls Present `work` after it took it (XeSS-FG's work goes to the queue then);
    // the call takes `own` at least. The GPU idles when the first work, or XeSS-FG's, is not there when it could
    // begin with it. Nothing of the GPU's times is in XeLL's reports.
    // The game's own work comes in three submissions: a share listShare[i] of `gpu`, listAt[i] after the first one.
    double gpu = 0, fgGpu = 0, submit = 0, relAfter = 0, gpuSpread = 0.4;
    double listShare[3] = { 1, 0, 0 }, listAt[3] = { 0, 0, 0 };
    // hidden: the GPU can begin with a submission only this long after it was made, and no stamp says so (work of
    // another queue that the frame's work waits for)
    double hidden = 0;
    // (only for the tests of the check's direct reading) frame caps, 0 = none: xellCap, XeLL's interval: its sleep
    // holds a frame until its release of the frame before + xellCap (the pacer's wait comes after it); ownCap, the game's
    // own limit: the game thread calls xellSleep no sooner than ownCap after its call before; display (gpu > 0): a
    // Present returns no sooner than display after the one before (FIFO, a frame limiter)
    double xellCap = 0, ownCap = 0, display = 0;
    double callLast = 0, xellLast = 0;   // the game thread's last call of xellSleep, and when XeLL released it
    // (only for the test of a Present under way) callInPresent > 0: the game thread calls xellSleep no sooner than this
    // long after the render thread called the Present of the frame before (Death Stranding 2 at 4x: about 6 ms into a
    // Present that stands 14 ms and more). stampsAsBefore: the GPU's side hands over its Presents as GpuSide.cpp did
    // until 2026-12-18, none at all while the newest one is under way
    double callInPresent = 0;
    bool stampsAsBefore = false;
    enum { N = 256, kFirst = 96 };
    double gFirst[N] = {}, gFg[N] = {}, gOwn[N] = {}, gDone[N] = {};
    double gSubT[N][4] = {}, gSubDone[N][4] = {};   // a frame's submissions: the game's three and XeSS-FG's
    double gIdle = 0;                               // the time the GPU waited for work inside a frame or before it, so far
    uint32_t gRead = kFirst + 3;   // the newest frame whose GPU times the pacer was given
    double simS[N] = {}, ready[N] = {}, rsS[N] = {}, prE[N] = {}, prS[N] = {};
    double release = 0;      // work > 0: when XeSS-FG let the newest frame's Present return (or would have)
    double dry = 0;          // ... and the time the GPU ran dry so far
    uint32_t next = kFirst + 4;
    Rng rng;

    explicit Game(uint64_t seed) : rng(seed)
    {
        // four frames that are done, as far as the next ones need them
        for (uint32_t f = kFirst; f < next; ++f)
        {
            const double t = 1000.0 + (f - kFirst) * stage;
            simS[f % N] = t; ready[f % N] = t + cpu; rsS[f % N] = t + cpu; prE[f % N] = t + cpu + stage;
            gFirst[f % N] = gFg[f % N] = gOwn[f % N] = gDone[f % N] = t + cpu + stage;
        }
    }
    // the newest Presents that have been called by `now`, with the stamps that exist by then, oldest first (GpuSide.cpp's
    // GpuSideStamps): the newest can be under way (no presE)
    int GpuStampsAt(double now, GpuStamps* out, int max) const
    {
        if (gpu <= 0) return 0;
        int n = 0;
        for (uint32_t f = next > kFirst + (uint32_t) max ? next - max : (uint32_t) kFirst; f < next && n < max; ++f)
        {
            if (prS[f % N] > now) break;   // not called yet
            const bool under = prE[f % N] > now;
            if (under && stampsAsBefore) return 0;
            out[n].first = Ns(gFirst[f % N]); out[n].presS = Ns(prS[f % N]); out[n].fg = Ns(gFg[f % N]); out[n].presE = under ? 0 : Ns(prE[f % N]);
            out[n].doneR = gOwn[f % N] <= now ? Ns(gOwn[f % N]) : 0; out[n].doneD = gDone[f % N] <= now ? Ns(gDone[f % N]) : 0;
            out[n].nsub = 0;
            if (f % 8 == 0)   // a sampled frame
                for (int i = 0; i < 4; ++i)
                {
                    if (gSubT[f % N][i] <= 0) continue;
                    out[n].subT[out[n].nsub] = Ns(gSubT[f % N][i]);
                    out[n].subDone[out[n].nsub] = gSubDone[f % N][i] <= now ? Ns(gSubDone[f % N][i]) : 0;
                    ++out[n].nsub;
                }
            out[n].nall = out[n].nsub;
            ++n;
            if (under) break;
        }
        return n;
    }
    // the frames the GPU has finished by `now` and the pacer has not been given yet, oldest first (GpuSide.cpp's
    // GpuSideNext): false when there is none
    bool GpuNext(double now, double* start, double* end, double* frame, double* after, double* turn)
    {
        if (gpu <= 0 || gRead + 1 >= next || gDone[(gRead + 1) % N] > now) return false;
        const uint32_t f = ++gRead;
        *start = gDone[(f - 1) % N] - gFirst[f % N];
        *end = gOwn[f % N] - gFg[f % N];
        *frame = gDone[f % N] - std::max(gFirst[f % N], gDone[(f - 1) % N]);
        *after = gDone[f % N] - prE[f % N];
        *turn = prE[f % N] - gOwn[f % N];
        return true;
    }
    // when the game thread calls xellSleep for the frame `next`: it is done with the frame before, and the engine
    // lets it go on (and its own frame limit, if it has one)
    double Call() const
    {
        double c = std::max(ready[(next - 1) % N], rsS[(next - 2) % N] + render);
        if (callInPresent > 0) c = std::max(c, prS[(next - 1) % N] + callInPresent);
        return ownCap > 0 ? std::max(c, callLast + ownCap) : c;
    }
    // when XeLL's sleep lets the frame `next` go on: at once, or at XeLL's interval after the frame before
    double Release() const { return xellCap > 0 ? std::max(Call(), xellLast + xellCap) : Call(); }
    static uint64_t Ns(double ms) { return (uint64_t) (ms * 1e6 + 0.5); }
    // XeLL's reports at the time `now`: the 64 newest frames, with the stamps that exist by then
    void Reports(double now, XellFrameReport* r) const
    {
        memset(r, 0, 64 * sizeof(*r));
        for (int i = 0; i < 64 && next - 1 - i >= kFirst; ++i)
        {
            const uint32_t f = next - 1 - i;
            r[i].id = f;
            if (simS[f % N] <= now) r[i].simS = Ns(simS[f % N]);
            if (rsS[f % N] <= now) r[i].rsS = Ns(rsS[f % N]);
            if (prE[f % N] <= now) r[i].prE = Ns(prE[f % N]);
            if (work > 0 && prS[f % N] > 0 && prS[f % N] <= now) r[i].prS = Ns(prS[f % N]);
        }
    }
    // the frame `next` starts its simulation `wait` ms after XeLL released it (after the call, without XeLL's
    // interval); returns how late it came for the render thread
    double Start(double wait)
    {
        const double go = Release();
        callLast = Call();
        xellLast = go;
        const double s = go + wait;
        const uint32_t f = next++;
        const double free = prE[(f - 1) % N];
        simS[f % N] = s;
        ready[f % N] = table ? s + table[(f - kFirst) % tableN] : s + cpu + rng.Exp(jitter);
        const double late = std::max(0.0, ready[f % N] - free);
        rsS[f % N] = std::max(ready[f % N], free);
        const double took = std::max(5.0, stage + spread * rng.Normal()) + (wait > 0 ? waitCost : 0);
        if (gpu > 0)
        {
            rsS[f % N] = std::max(ready[f % N], free);
            gFirst[f % N] = rsS[f % N] + submit;
            const double call = rsS[f % N] + std::max(submit + 0.2, work + workSpread * rng.Normal());
            prS[f % N] = call;
            prE[f % N] = std::max(call + own, gDone[(f - 1) % N] + relAfter);
            if (display > 0) prE[f % N] = std::max(prE[f % N], prE[(f - 1) % N] + display);
            gFg[f % N] = call + 0.3;
            // the GPU: one submission after the other, each from where it is free and has it; then XeSS-FG's
            const double own = std::max(1.0, gpu + gpuSpread * rng.Normal());
            double at = gDone[(f - 1) % N];
            for (int i = 0; i < 3; ++i)
            {
                if (listShare[i] <= 0) { gSubT[f % N][i] = gSubDone[f % N][i] = 0; continue; }
                gSubT[f % N][i] = std::min(gFirst[f % N] + listAt[i], call);
                if (gSubT[f % N][i] + hidden > at) { gIdle += gSubT[f % N][i] + hidden - at; at = gSubT[f % N][i] + hidden; }
                at += own * listShare[i];
                gSubDone[f % N][i] = at;
            }
            gOwn[f % N] = at;
            if (gFg[f % N] + hidden > at) { gIdle += gFg[f % N] + hidden - at; at = gFg[f % N] + hidden; }
            gDone[f % N] = at + fgGpu;
            gSubT[f % N][3] = gFg[f % N]; gSubDone[f % N][3] = gDone[f % N];
            return late;
        }
        if (work > 0)
        {
            if (release <= 0) release = free;
            const double call = rsS[f % N] + std::max(1.0, work + workSpread * rng.Normal());
            double rel = release + took;
            if (call > rel + slack) { dry += call - rel - slack; rel = call - slack; }
            release = rel;
            prS[f % N] = call;
            prE[f % N] = std::max(call + own, rel);
            return late;
        }
        prE[f % N] = rsS[f % N] + took - std::min(late, absorb);
        return late;
    }
};

// ---------------------------------------------------------------------------------------------------------------
// The arithmetic of main 37f1de3: shim/src/dll/XellHook.cpp, AutoPaceWait, lines 180 - 308, with
//   the statics as members, g_chk -> chk, g_autoMarginMs -> marginMs, XLog -> Log,
//   QueryPerformanceCounter -> the simulated time `nowNs`, g_reports -> the simulated reports `r`,
//   the sleep (NtDelayExecution and the spin) -> the wait is exactly sleepMs and nothing is spun.
// Nothing else is changed. Returns the wait in ms.

struct OldPace
{
    lowlat::Check chk;
    double marginMs = 0;

    double gHist[3] = { 0, 0, 0 }; int gN = 0, since = 0; double uncappedMs = 0;
    double cpuBase = 1e9, cpuKept = 0; int queued = 0, waitRun = 0;
    double sumSleep = 0, sumSpin = 0, sumFrame = 0, sumLat = 0; int nCalls = 0, slept = 0, nFrame = 0, nLat = 0;
    double lastLeft = 0, lastG = 0, lastCpu = 0, lastWaitMs = 0; uint32_t lastQ = 0, latTop = 0;
    uint64_t lastNs = 0;
    int fgSaid = -1, said = 0;

    void Gpu(double, double, double, double, double) {}   // it knew nothing of the GPU's side
    void GpuFrames(const GpuStamps*, int) {}
    double Step(uint64_t nowNs, const XellFrameReport* r, uint32_t frame, bool fgOnNow)
    {
        const double kStartCpuMs = 10, kQueueMs = 4, kCpuFloorMs = 0.5; const int kStartFrames = 90, kQueueFrames = 30;
        const int fgOn = fgOnNow;
        if (fgOn != fgSaid)
        {
            fgSaid = fgOn;
            Log("low latency: %s (frame generation %s, %s)", fgOn ? "frames are held back in xellSleep" : "no wait", fgOn ? "on" : "off",
                "test");
        }
        const double dtMs = lastNs ? (double) (nowNs - lastNs) / 1e6 : 0;   // this frame: from the xellSleep before to this one
        const double waitedMs = lastWaitMs;                                  // ... and the wait that was in it
        lastNs = nowNs; lastWaitMs = 0;
        const auto reset = [&](bool all) { uncappedMs = 0; gN = 0; since = 0; waitRun = 0; cpuBase = 1e9; queued = 0; if (all) cpuKept = 0; chk.Reset(all); };
        if (!fgOn) { reset(true); lastNs = 0; return 0; }
        uint32_t top = 0, low = 0xFFFFFFFFu; uint64_t topE = 0, topS = 0, lowE = 0; double cpuMin = 1e9;
        for (int i = 0; i < 64; ++i)
        {
            if (!r[i].id || !r[i].prE) continue;   // not finished yet: frames in flight
            if (r[i].simS && r[i].rsS > r[i].simS)
            {
                const double c = (r[i].rsS - r[i].simS) / 1e6;
                if (c >= kCpuFloorMs && c < 1000 && c < cpuMin) cpuMin = c;
            }
            if (r[i].id > top) { top = r[i].id; topE = r[i].prE; topS = r[i].simS; }
            if (r[i].id < low) { low = r[i].id; lowE = r[i].prE; }
        }
        if (!top || top == low || topE <= lowE || frame <= top || frame - top > 16) return 0;
        double latMs = 0;
        if (top != latTop && topS && topE > topS && topE - topS < 1000000000ull) { latMs = (double) (topE - topS) / 1e6; latTop = top; }
        const double gMs = (topE - lowE) / 1e6 / (top - low);
        if (gMs > 150) { reset(false); return 0; }   // a loading screen
        if (uncappedMs <= 0)
        {
            if (++since < 30) return 0;
            since = 0;
            gHist[gN++ % 3] = gMs;
            if (gN < 3) return 0;
            const double hi = std::max({gHist[0], gHist[1], gHist[2]}), lo = std::min({gHist[0], gHist[1], gHist[2]});
            if (hi < lo * 1.03) { uncappedMs = (gHist[0] + gHist[1] + gHist[2]) / 3; Log("low latency: frame time %.2f ms without a wait, frame %u", uncappedMs, frame); }
            return 0;
        }
        const bool started = waitRun >= kStartFrames && cpuMin < 1e8;
        if (started)
        {
            if (gMs < uncappedMs * 1.3) cpuBase = cpuMin < cpuBase ? cpuMin : cpuBase + (cpuMin - cpuBase) * 0.002;
            if (cpuMin > cpuBase + kQueueMs && gMs > uncappedMs)
            {
                if (++queued >= kQueueFrames) { Log("low latency: a queue of %.1f ms over %.1f, frame time %.2f -> %.2f ms", cpuMin - cpuBase, cpuBase, uncappedMs, gMs); uncappedMs = gMs; queued = 0; }
            }
            else queued = 0;
            if (gMs < uncappedMs) uncappedMs = std::max(gMs, uncappedMs * 0.999);   // a lighter scene
            cpuKept = cpuMin;
        }
        const double g = gMs < uncappedMs ? gMs : uncappedMs;
        if ((double) nowNs - (double) topE > 1e9 || (double) topE - (double) nowNs > 1e9)
        { if (said++ < 3) Log("low latency: newest finished frame %.0f ms from now (a stall, or another clock), no wait", ((double) nowNs - (double) topE) / 1e6); return 0; }
        const uint32_t q = frame - top - 1;
        const double cpuMs = started ? cpuMin : cpuKept > 0 ? cpuKept : kStartCpuMs;
        const double leftMs = ((double) topE - (double) nowNs) / 1e6 + q * g - cpuMs - marginMs - chk.shortMs;
        lastLeft = leftMs; lastG = g; lastQ = q; lastCpu = cpuMs;
        double sleepMs = leftMs < 0 ? 0 : leftMs > g * 2 ? g * 2 : leftMs;
        if (chk.Frame((double) nowNs / 1e9, dtMs, waitedMs, latMs, started || cpuKept > 0, Log)) ++waitRun;
        else { sleepMs = 0; waitRun = 0; queued = 0; }
        if (dtMs > 0 && dtMs < 250) { sumFrame += dtMs; ++nFrame; }
        if (latMs > 0) { sumLat += latMs; ++nLat; }
        if (sleepMs > 0)
        {
            sumSpin += 0;
            lastWaitMs = sleepMs;
            sumSleep += lastWaitMs; ++slept;
        }
        if (++nCalls == 300)
        {
            Log("low latency: waited in %d of %d frames, %.1f ms each; frame %.2f ms; start -> present end %.1f ms (%d frames); last: %.1f ms left, "
                "%u in flight, frame %.2f ms (without a wait %.2f), cpu %.1f ms, %.2f ms spun",
                slept, nCalls, slept ? sumSleep / slept : 0.0, nFrame ? sumFrame / nFrame : 0.0, nLat ? sumLat / nLat : 0.0, nLat, lastLeft, lastQ,
                lastG, uncappedMs, lastCpu, slept ? sumSpin / slept : 0.0);
            nCalls = slept = nFrame = nLat = 0; sumSleep = sumSpin = sumFrame = sumLat = 0;
        }
        return sleepMs;
    }
};

#ifndef PACE_TEST_BEFORE
// AutoPace, called as XellHook.cpp's AutoPaceWait calls it
struct NewPace
{
    AutoPace p;
    void Gpu(double start, double end, double frame, double after, double turn) { p.Gpu(start, end, frame, after, turn); }
    void GpuFrames(const GpuStamps* f, int n) { p.GpuFrames(f, n); }
    double Step(uint64_t nowNs, const XellFrameReport* r, uint32_t frame, bool fgOn)
    {
        if (!p.Start(nowNs, fgOn, true, "test", Log)) return 0;
        const double w = p.Wait(r, frame, Log);
        if (w < 0) return 0;
        if (w > 0) p.Slept(w, 0);
        p.Done(Log);
        return w;
    }
    // as it was before 2026-12: the check's members as they are made, the lowest simulation -> render submit as it is
    void AsBefore(bool check, bool term)
    {
        if (check) { p.chk.cutCost = p.chk.cutMaxMs = p.chk.cutSumMs = p.chk.regimeFrame = 0; p.chk.abCost = lowlat::Check::kCost; }
        if (term) p.ownQueue = false;
    }
};
#endif

// ---------------------------------------------------------------------------------------------------------------
// A run: a game, a pacer, and what happened

struct Frame { double t, wait, submit, latency, interval, late, cut, term, verdict, gpuLat, gpuInterval, gpuIdle, more; };   // verdict: when the check last gave one (s)
struct Change { int at; void (*what)(Game&); };   // the game changes at this frame
struct Run
{
    std::vector<Frame> f;
    std::vector<std::string> log;
    uint64_t hash = 14695981039346656037ull;   // of every frame's wait, bit for bit
    // the mean of a figure over the frames [from, to) that have it
    double Mean(int from, int to, double Frame::* m) const
    {
        double s = 0; int n = 0;
        for (int i = std::max(from, 0); i < to && i < (int) f.size(); ++i) { s += f[i].*m; ++n; }
        return n ? s / n : 0;
    }
    int Find(const char* text, int nth = 1) const   // the frame at which the nth log line with this text was written; -1: none
    {
        for (size_t i = 0; i < log.size(); ++i)
            if (strstr(log[i].c_str(), text) && --nth == 0) return At(log[i]);
        return -1;
    }
    int Count(const char* text) const
    {
        int n = 0;
        for (const std::string& l : log) n += strstr(l.c_str(), text) != nullptr;
        return n;
    }
    int At(const std::string& line) const   // the frame that was under way at the line's time
    {
        const double t = atof(line.c_str());
        for (size_t i = 0; i < f.size(); ++i) if (f[i].t >= t - 1e-6) return (int) i;
        return (int) f.size();
    }
};

template <class Pace> static Run Play(Game game, Pace& pace, int frames, const std::vector<Change>& changes = {}, int fgOffFrom = -1, int fgOffTo = -1)
{
    Run run;
    g_log = &run.log;
    XellFrameReport r[64];
    double lastE = 0, lastD = 0;
    for (int i = 0; i < frames; ++i)
    {
        for (const Change& c : changes) if (c.at == i) c.what(game);
        // the pacer runs when XeLL's own sleep has let the frame go on (at once without XeLL's interval)
        const double call = game.Call(), now = game.Release();
        const uint32_t id = game.next;
        g_logAt = now / 1000.0;
        game.Reports(now, r);
        const bool fgOn = !(i >= fgOffFrom && i < fgOffTo);
        double gs, ge, gf, ga, gt;
        while (game.GpuNext(now, &gs, &ge, &gf, &ga, &gt)) pace.Gpu(gs, ge, gf, ga, gt);
        GpuStamps stamps[32];
        pace.GpuFrames(stamps, game.GpuStampsAt(now, stamps, 32));
        pace_xell(pace, now - call, game.xellCap > 0);
        const double wait = pace.Step(Game::Ns(now), r, id, fgOn);
        const double late = game.Start(wait);
        Frame fr;
        fr.gpuLat = game.gpu > 0 ? game.gDone[id % Game::N] - game.simS[id % Game::N] : 0;
        fr.gpuInterval = game.gpu > 0 && lastD ? game.gDone[id % Game::N] - lastD : 0;
        lastD = game.gDone[id % Game::N];
        fr.gpuIdle = game.gIdle;   // so far
        fr.t = now / 1000.0;
        fr.wait = wait;
        fr.submit = game.rsS[id % Game::N] - game.simS[id % Game::N];
        fr.latency = game.prE[id % Game::N] - game.simS[id % Game::N];
        fr.interval = lastE ? game.prE[id % Game::N] - lastE : game.stage;
        fr.late = late;
        fr.cut = pace_cut(pace);
        fr.term = pace_term(pace);
        fr.verdict = pace_verdict(pace);
        fr.more = pace_more(pace);
        lastE = game.prE[id % Game::N];
        run.f.push_back(fr);
        uint64_t bits;
        memcpy(&bits, &wait, 8);
        for (int k = 0; k < 8; ++k) { run.hash ^= (bits >> (8 * k)) & 0xff; run.hash *= 1099511628211ull; }
    }
    g_log = nullptr;
    return run;
}
static double pace_cut(const OldPace& p) { return p.chk.shortMs; }
static double pace_term(const OldPace& p) { return p.lastCpu; }
static double pace_verdict(const OldPace& p) { return p.chk.lastAt; }
static double pace_more(const OldPace&) { return 0; }
static void pace_xell(OldPace&, double, bool) {}
#ifndef PACE_TEST_BEFORE
static double pace_cut(const NewPace& p) { return p.p.chk.shortMs; }
static double pace_term(const NewPace& p) { return p.p.lastCpu; }
static double pace_verdict(const NewPace& p) { return p.p.chk.lastAt; }
static double pace_more(const NewPace& p) { return p.p.gpuMoreMs; }
static void pace_xell(NewPace& p, double heldMs, bool interval) { p.p.xellHeldMs = heldMs; p.p.xellInterval = interval; }
#endif

// the games
static Game Night(uint64_t seed) { return Game(seed); }   // the defaults: Wuthering Waves 4x at night, frame latency 6
static Game Day(uint64_t seed)
{
    Game g(seed);
    g.cpu = 10.5; g.jitter = 0.5; g.stage = 23.7; g.spread = 0.8;   // a frame needs little more than the fastest one
    return g;
}
static Game NightLatency3(uint64_t seed)
{
    Game g(seed);
    g.stage = 26.5; g.absorb = 6;   // Present waits for the GPU: a frame that is a few ms late loses nothing
    return g;
}
static Game Steady(uint64_t seed)
{
    Game g(seed);
    g.jitter = 0.3; g.spread = 0.25;   // a game whose frames are all alike: the prediction is right to half a millisecond
    return g;
}

static int g_checks = 0, g_fails = 0;
static void Ok(bool cond, const char* fmt, ...)
{
    ++g_checks;
    if (cond) return;
    ++g_fails;
    va_list ap;
    va_start(ap, fmt);
    printf("FAIL: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

// ---------------------------------------------------------------------------------------------------------------
// 1. the same results as before

struct Case { const char* name; Game game; double margin; bool check; std::vector<Change> changes; int fgOffFrom, fgOffTo; };
static std::vector<Case> Cases()
{
    std::vector<Case> c;
    c.push_back({ "night", Night(1), 0, true, {}, -1, -1 });
    c.push_back({ "day", Day(2), 0, true, {}, -1, -1 });
    c.push_back({ "night, auto:2", Night(3), 2, true, {}, -1, -1 });
    c.push_back({ "night, auto:8", Night(4), 8, true, {}, -1, -1 });
    c.push_back({ "night, auto:-3, no check", Night(5), -3, false, {}, -1, -1 });
    c.push_back({ "day, then night", Day(6), 0, true, { { 4000, [](Game& g) { g.cpu = 10.9; g.jitter = 1.5; g.stage = 25.1; g.spread = 1.1; g.absorb = 0.5; } } }, -1, -1 });
    c.push_back({ "night, frame generation off for a while", Night(7), 0, true, {}, 3000, 3400 });
    c.push_back({ "night, a loading screen and a lighter scene after it", Night(8), 0, true,
                  { { 2500, [](Game& g) { g.stage = 400; } }, { 2520, [](Game& g) { g.stage = 21; g.cpu = 8; } } }, -1, -1 });
    return c;
}

static void Before()
{
    // every frame's wait and every log line of the arithmetic of 37f1de3; and, with AutoPace.h, that it gives the same
    for (const Case& c : Cases())
    {
        OldPace o;
        o.marginMs = c.margin;
        o.chk.on = c.check;
        const Run a = Play(c.game, o, 12000, c.changes, c.fgOffFrom, c.fgOffTo);
        printf("before: %-52s %5d frames, waits %016llx, %3d log lines, mean wait %.3f ms, latency %.2f ms, cut %.2f ms\n", c.name, (int) a.f.size(),
               (unsigned long long) a.hash, (int) a.log.size(), a.Mean(0, 12000, &Frame::wait), a.Mean(0, 12000, &Frame::latency), a.f.back().cut);
        for (const std::string& l : a.log) printf("    %s\n", l.c_str());
#ifndef PACE_TEST_BEFORE
        NewPace n;
        n.AsBefore(true, true);
        n.p.marginMs = c.margin;
        n.p.chk.on = c.check;
        const Run b = Play(c.game, n, 12000, c.changes, c.fgOffFrom, c.fgOffTo);
        size_t firstDiff = 0;
        while (firstDiff < a.f.size() && a.f[firstDiff].wait == b.f[firstDiff].wait) ++firstDiff;
        Ok(a.hash == b.hash && firstDiff == a.f.size(), "%s: AutoPace as before gives another wait at frame %d (%.6f, before %.6f)", c.name, (int) firstDiff,
           firstDiff < b.f.size() ? b.f[firstDiff].wait : 0.0, firstDiff < a.f.size() ? a.f[firstDiff].wait : 0.0);
        Ok(a.log == b.log, "%s: AutoPace as before writes other log lines (%d, before %d)", c.name, (int) b.log.size(), (int) a.log.size());
        // and with nothing that starts a frame early on purpose, the new CPU term is the old one (no margin, and no
        // cut yet: up to the first cut)
        if (c.margin <= 0)
        {
            NewPace t;
            t.AsBefore(true, false);
            t.p.marginMs = c.margin;
            t.p.chk.on = c.check;
            const Run d = Play(c.game, t, 12000, c.changes, c.fgOffFrom, c.fgOffTo);
            const int cut = a.Find("shorter from here on");
            const int upTo = cut < 0 ? (int) a.f.size() : cut;
            int same = 0;
            while (same < upTo && a.f[same].wait == d.f[same].wait) ++same;
            Ok(same == upTo, "%s: the new CPU term gives another wait at frame %d, before anything started a frame early (first cut at %d)", c.name, same, cut);
        }
#endif
    }
}

#ifndef PACE_TEST_BEFORE
// ---------------------------------------------------------------------------------------------------------------
// 2. the night of 2026-12-08

static void Show(const char* name, const Run& r, int from, int to)
{
    printf("  %-44s frames %5d-%5d: wait %5.2f ms, frame %6.3f ms, sim -> render submit %5.2f ms, latency %5.2f ms, cut %.2f ms, CPU term %.1f ms\n", name,
           from, to, r.Mean(from, to, &Frame::wait), r.Mean(from, to, &Frame::interval), r.Mean(from, to, &Frame::submit), r.Mean(from, to, &Frame::latency),
           r.f[std::min(to, (int) r.f.size()) - 1].cut, r.f[std::min(to, (int) r.f.size()) - 1].term);
}
static void Lines(const Run& r, const char* text, int most = 6)
{
    for (const std::string& l : r.log)
        if (strstr(l.c_str(), text) && most-- > 0) printf("      %s\n", l.c_str());
}

static void Night20261208()
{
    const int kFrames = 24000;   // 10 minutes
    for (uint64_t seed = 11; seed <= 13; ++seed)
    {
        printf("night, seed %d\n", (int) seed);
        const Game game = Night(seed);
        // the figures without any wait, for comparison: the check off and the wait pushed away by a margin no frame can meet
        NewPace none;
        none.p.chk.on = false; none.p.marginMs = 1000;
        const Run r0 = Play(game, none, 4000);
        const double noWaitSubmit = r0.Mean(1000, 4000, &Frame::submit), noWaitLatency = r0.Mean(1000, 4000, &Frame::latency),
                     noWaitFrame = r0.Mean(1000, 4000, &Frame::interval);
        Show("no wait", r0, 1000, 4000);
        Ok(std::abs(noWaitSubmit - (2 * game.stage - game.render)) < 1.5, "no wait: sim -> render submit %.1f ms, the model says 2 frame times less the render thread's %.1f",
           noWaitSubmit, 2 * game.stage - game.render);

        // as it was: the check's cut by the wait's length, the lowest simulation -> render submit as it is
        NewPace was;
        was.AsBefore(true, true);
        const Run a = Play(game, was, kFrames);
        const int cutA = a.Find("shorter from here on");
        Ok(cutA > 0, "as before: no cut at all");
        if (cutA > 0)
        {
            const double cut = a.f[cutA + 1].cut, paced = a.Mean(cutA - 700, cutA - 400, &Frame::latency);
            Show("as before, ahead of the cut", a, cutA - 700, cutA - 400);
            Show("as before, 2 - 9 s after it", a, cutA + 80, cutA + 360);
            Show("as before, 20 - 60 s after it", a, cutA + 800, cutA + 2400);
            Lines(a, "costs frame time");
            Lines(a, "a queue of", 3);
            Ok(cut >= 5 && cut <= 11, "as before: the cut is %.1f ms, the night's was 7.4 of 13.6", cut);
            Ok(a.Mean(cutA + 800, cutA + 2400, &Frame::submit) > noWaitSubmit - 6, "as before: sim -> render submit %.1f ms after the cut, the state without a wait has %.1f",
               a.Mean(cutA + 800, cutA + 2400, &Frame::submit), noWaitSubmit);
            Ok(a.Mean(cutA + 800, cutA + 2400, &Frame::latency) > paced + 18, "as before: latency %.1f ms after the cut, %.1f ahead of it",
               a.Mean(cutA + 800, cutA + 2400, &Frame::latency), paced);
            Ok(a.Mean(cutA + 800, cutA + 2400, &Frame::term) > game.cpu + 12, "as before: the CPU term is %.1f ms after the cut, the CPU time is %.1f",
               a.Mean(cutA + 800, cutA + 2400, &Frame::term), game.cpu);
            Ok(a.Count("a queue of") >= 3, "as before: the queue rule fires %d times", a.Count("a queue of"));
        }

        // as it is: the cut by the cost, the CPU term without the pacer's own queue
        NewPace now;
        const Run b = Play(game, now, kFrames);
        const int cutB = b.Find("shorter from here on");
        Ok(cutB > 0, "now: no cut at all");
        if (cutB > 0)
        {
            const double paced = b.Mean(cutB - 700, cutB - 400, &Frame::latency), cost = b.Mean(cutB - 700, cutB - 400, &Frame::interval) - noWaitFrame;
            const double cut = b.f.back().cut;
            Show("now, ahead of the cut", b, cutB - 700, cutB - 400);
            Show("now, the last 2 minutes", b, kFrames - 4800, kFrames);
            Lines(b, "costs frame time");
            Lines(b, "is kept", 4);
            Lines(b, "their own queue", 2);
            const double after = b.Mean(kFrames - 4800, kFrames, &Frame::latency);
            Ok(cost > 0.4 && cost < 1.2, "ahead of the cut the wait costs %.2f ms of frame time, the night's cost was 0.65 and 0.88", cost);
            Ok(b.f[cutB + 1].cut >= 1.0 && b.f[cutB + 1].cut <= AutoPace::kCutMaxMs + 1e-9, "now: the first cut is %.2f ms", b.f[cutB + 1].cut);
            Ok(cut >= 1.0 && cut <= AutoPace::kCutSumMs + 1e-9, "now: all cuts are %.2f ms at the end", cut);
            Ok(b.Count("no wait for") == 0, "now: the wait was given up %d times", b.Count("no wait for"));
            // the frames start `cut` earlier; a little of it comes back, because the wait that cost made the frame time longer
            // than the one the pacer plans with, which started every frame early by itself
            Ok(after > paced - 1.5 && after < paced + cut + 1.5, "now: latency %.1f ms at the end, %.1f ahead of the cut, the cut is %.2f", after, paced, cut);
            Ok(b.Mean(kFrames - 4800, kFrames, &Frame::interval) - noWaitFrame < 0.45, "now: the wait still costs %.2f ms of frame time at the end",
               b.Mean(kFrames - 4800, kFrames, &Frame::interval) - noWaitFrame);
            Ok(std::abs(b.Mean(kFrames - 4800, kFrames, &Frame::term) - game.cpu) < 1.2, "now: the CPU term is %.1f ms at the end, the CPU time %.1f",
               b.Mean(kFrames - 4800, kFrames, &Frame::term), game.cpu);
            Ok(noWaitLatency - after > 15, "now: latency %.1f ms, without a wait %.1f", after, noWaitLatency);
        }

        // the old cut with the new CPU term: no run-away, the frames stay as early as the cut made them
        NewPace mixed;
        mixed.AsBefore(true, false);
        const Run m = Play(game, mixed, kFrames);
        const int cutM = m.Find("shorter from here on");
        if (cutM > 0 && cutM + 2400 < kFrames)
        {
            const double cut = m.f[cutM + 1].cut, paced = m.Mean(cutM - 700, cutM - 400, &Frame::latency);
            Show("old cut, new CPU term, 20 - 60 s after", m, cutM + 800, cutM + 2400);
            Ok(m.Mean(cutM + 800, cutM + 2400, &Frame::latency) < paced + cut + 2.5 && m.Mean(cutM + 800, cutM + 2400, &Frame::term) < game.cpu + 1.5,
               "old cut, new CPU term: latency %.1f ms after a cut of %.1f (%.1f ahead of it), CPU term %.1f", m.Mean(cutM + 800, cutM + 2400, &Frame::latency), cut,
               paced, m.Mean(cutM + 800, cutM + 2400, &Frame::term));
        }
        else Ok(false, "old cut, new CPU term: no cut (%d)", cutM);
    }
}

// a margin of the user's (IGDEXT_XELL_CAP=auto:<ms>), without the check
static void Margins()
{
    struct { const char* name; Game game; double margin; bool runsAway; } t[] = {
        { "night, auto:2", Night(21), 2, false },     // run r of 2026-12-08: held
        { "night, auto:8", Night(22), 8, true },
        { "steady game, auto:2", Steady(23), 2, true },   // a prediction that is right to half a millisecond: 2 ms is past it
    };
    printf("margins\n");
    for (auto& c : t)
    {
        NewPace none;
        none.p.chk.on = false; none.p.marginMs = 0;
        const Run z = Play(c.game, none, 6000);
        const double paced = z.Mean(3000, 6000, &Frame::latency);
        NewPace was;
        was.AsBefore(true, true);
        was.p.chk.on = false; was.p.marginMs = c.margin;
        const Run a = Play(c.game, was, 6000);
        NewPace now;
        now.p.chk.on = false; now.p.marginMs = c.margin;
        const Run b = Play(c.game, now, 6000);
        Show(c.name, z, 3000, 6000);
        Show("  with the margin, old CPU term", a, 3000, 6000);
        Show("  with the margin, new CPU term", b, 3000, 6000);
        const double la = a.Mean(3000, 6000, &Frame::latency), lb = b.Mean(3000, 6000, &Frame::latency);
        if (c.runsAway) Ok(la > paced + c.margin + 8, "%s: the old CPU term should run away: latency %.1f ms, %.1f without the margin", c.name, la, paced);
        else Ok(la < paced + c.margin + 2.5, "%s: the old CPU term should hold: latency %.1f ms, %.1f without the margin", c.name, la, paced);
        // what the margin means: every frame that much earlier, so the latency is that much higher, no more
        Ok(lb > paced + c.margin - 2.5 && lb < paced + c.margin + 2.5, "%s: new CPU term: latency %.1f ms, %.1f without the margin", c.name, lb, paced);
        Ok(std::abs(b.Mean(3000, 6000, &Frame::term) - c.game.cpu) < 1.5, "%s: new CPU term %.1f ms, the CPU time is %.1f", c.name, b.Mean(3000, 6000, &Frame::term),
           c.game.cpu);
    }
    // a margin that starts frames later changes nothing in the CPU term's rule
    NewPace a, b;
    a.AsBefore(true, true);
    a.p.chk.on = b.p.chk.on = false;
    a.p.marginMs = b.p.marginMs = -3;
    const Run ra = Play(Night(24), a, 6000), rb = Play(Night(24), b, 6000);
    Ok(ra.hash == rb.hash, "auto:-3: the new CPU term gives other waits than the old one");
}

// ---------------------------------------------------------------------------------------------------------------
// 3. the check's new members

static void NoCutWhereNothingCosts()
{
    printf("no cost, no cut\n");
    struct { const char* name; Game game; } t[] = { { "day", Day(31) }, { "night, frame latency 3", NightLatency3(32) } };
    for (auto& c : t)
    {
        NewPace now;
        const Run r = Play(c.game, now, 24000);
        Show(c.name, r, 19200, 24000);
        Lines(r, "is kept", 2);
        Ok(r.f.back().cut == 0 && r.Count("shorter from here on") == 0 && r.Count("no wait for") == 0, "%s: cut %.2f ms, %d cuts, given up %d times", c.name,
           r.f.back().cut, r.Count("shorter from here on"), r.Count("no wait for"));
        Ok(r.Count("is kept") >= 2, "%s: kept %d times", c.name, r.Count("is kept"));
        // ... and nothing differs from before: the same waits as with the check's members as they are made and the old term
        NewPace was;
        was.AsBefore(true, true);
        const Run o = Play(c.game, was, 24000);
        Ok(o.Count("shorter from here on") > 0 || o.hash == r.hash, "%s: other waits than before although nothing was cut", c.name);
    }
}

static void Ceiling()
{
    // a wait that costs whatever its length: the cuts stop at the ceiling, then the wait is off for a while, as before
    printf("the ceiling\n");
    Game g = Night(41);
    g.jitter = 0.4;
    g.waitCost = 0.8;
    NewPace now;
    const Run r = Play(g, now, 24000);
    Lines(r, "shorter from here on");
    Lines(r, "no wait for", 2);
    double most = 0;
    for (const Frame& f : r.f) most = std::max(most, f.cut);
    Ok(most > 2.0 && most <= AutoPace::kCutSumMs + 1e-9, "the cuts reach %.2f ms, the ceiling is %.1f", most, AutoPace::kCutSumMs);
    Ok(r.Count("no wait for") >= 1, "a wait that still costs at the ceiling is given up for a while: %d times", r.Count("no wait for"));
}

static void LongerAgain()
{
    // 40 minutes of the night: after the cut the wait gets 0.5 ms longer at a regular check only, and the check after
    // that comes within a minute
    printf("longer again\n");
    NewPace now;
    const Run r = Play(Night(51), now, 96000);
    const int cut = r.Find("shorter from here on");
    Ok(cut > 0, "no cut");
    if (cut <= 0) return;
    // the frames at which the cut got smaller, and the frames at which the check gave a verdict (only the first few are
    // in the log)
    std::vector<int> steps, verdicts;
    for (int i = 1; i < (int) r.f.size(); ++i)
        if (r.f[i].verdict != r.f[i - 1].verdict) verdicts.push_back(i);
    for (int i = cut + 2; i < (int) r.f.size(); ++i)
        if (r.f[i].cut < r.f[i - 1].cut - 1e-9) steps.push_back(i);
    double lowest = 1e9, highest = 0;
    for (int i = cut + 2; i < (int) r.f.size(); ++i) { lowest = std::min(lowest, r.f[i].cut); highest = std::max(highest, r.f[i].cut); }
    printf("  cut at %.0f s; the wait got longer at", r.f[cut].t - r.f[0].t);
    for (int s : steps) printf(" %.0f s (%.2f)", r.f[s].t - r.f[0].t, r.f[s].cut);
    printf("; the cut between %.2f and %.2f ms; %d verdicts, %d cuts, %d times given up\n", lowest, highest, (int) verdicts.size(),
           r.Count("shorter from here on"), r.Count("no wait for"));
    Ok(!steps.empty(), "the wait never got longer again in 40 minutes");
    if (!steps.empty())
    {
        Ok(r.f[steps[0]].t - r.f[cut].t > lowlat::Check::kEveryS * 0.8, "the first lengthening comes %.0f s after the cut, a regular check is %.0f s away",
           r.f[steps[0]].t - r.f[cut].t, lowlat::Check::kEveryS);
        // the next verdict after a lengthening: within kAgainS and the time a check takes
        for (int s : steps)
        {
            double next = 1e9;
            for (int v : verdicts) if (v > s + 5) { next = r.f[std::min(v, (int) r.f.size() - 1)].t - r.f[s].t; break; }
            if (next < 1e8) Ok(next < lowlat::Check::kAgainS + 45, "the check after the lengthening at %.0f s comes %.0f s later", r.f[s].t - r.f[0].t, next);
        }
    }
    Ok(highest <= AutoPace::kCutSumMs + 1e-9 && r.Count("no wait for") == 0, "cut up to %.2f ms, given up %d times", highest, r.Count("no wait for"));
    Ok(r.Mean(48000, 96000, &Frame::interval) - Night(51).stage < 0.45, "the wait costs %.2f ms of frame time in the second half",
       r.Mean(48000, 96000, &Frame::interval) - Night(51).stage);
}

static void SceneChange()
{
    // by day the wait is kept; then night falls (the frame time 6 % longer, the frames more unequal). When does the
    // check look at the wait again? With the frame time watched: about a minute after the last verdict at the
    // earliest, and soon after the frame time has moved; without: at the next regular check, up to 10 minutes later.
    printf("nightfall\n");
    const int kDusk = 16000;
    const std::vector<Change> dusk = { { kDusk, [](Game& g) { g.cpu = 10.9; g.jitter = 1.5; g.stage = 25.1; g.spread = 1.1; g.absorb = 0.5; } } };
    const auto next = [&](const Run& r) {   // the first verdict after nightfall, in seconds after it
        for (int i = kDusk + 1; i < (int) r.f.size(); ++i)
            if (r.f[i].verdict != r.f[i - 1].verdict) return r.f[i].t - r.f[kDusk].t;
        return -1.0;
    };
    NewPace now;
    const Run r = Play(Day(61), now, 60000, dusk);
    NewPace old;
    old.p.chk.regimeFrame = 0;
    const Run o = Play(Day(61), old, 60000, dusk);
    printf("  night falls %.0f s after the start, %.0f s after the last verdict; the next verdict comes %.0f s later with the frame time watched, %.0f s later "
           "without\n",
           r.f[kDusk].t - r.f[0].t, r.f[kDusk].t - r.f[kDusk].verdict, next(r), next(o));
    Ok(next(r) > 0 && next(r) < 60, "with the frame time watched the next verdict comes %.0f s after nightfall", next(r));
    Ok(next(o) < 0 || next(o) > next(r) + 120, "without it the next verdict comes %.0f s after nightfall", next(o));
    // and by day, where the frame time does not move, watching it brings no check that would not have come anyway
    NewPace a, b;
    b.p.chk.regimeFrame = 0;
    const Run da = Play(Day(62), a, 60000), db = Play(Day(62), b, 60000);
    Ok(da.hash == db.hash, "by day the frame time watched gives other waits than without");
}

static void BackAndForth()
{
    // a game whose frame time goes back and forth between two scenes 7 % apart (night and day), and a wait that costs
    // nothing and lowers the latency: how often in an hour does the check take the wait away for its A window? The
    // frame time watched brings each scene's check after a regular check (kEveryS), not one at every change (until
    // 2026-12: 47 checks in place of 13 for a change every 45 s, 41 in place of 8 every 90 s)
    printf("back and forth between two scenes\n");
    const auto checks = [](double regimeFrame, double periodS) {
        lowlat::Check chk;
        chk.cutCost = AutoPace::kCutCost; chk.cutMaxMs = AutoPace::kCutMaxMs; chk.cutSumMs = AutoPace::kCutSumMs;
        chk.regimeFrame = regimeFrame;
        Rng rng(45);
        double t = 0, wait = 10;
        int n = 0;
        bool wasA = false;
        while (t < 3600)
        {
            const double frame = (((long) (t / periodS)) & 1 ? 26.3 * 1.07 : 26.3) + 0.15 * rng.Normal();
            const bool may = chk.Frame(t, frame, wait, (wait > 0 ? 38.0 : 64.0) + 0.15 * rng.Normal(), true, nullptr);
            t += frame / 1000;
            const bool inA = chk.state == lowlat::Check::A;
            if (inA && !wasA) ++n;
            wasA = inA;
            wait = may ? 10 : 0;
        }
        return n;
    };
    for (double period : { 45.0, 90.0, 180.0 })
    {
        const int off = checks(0, period), on = checks(AutoPace::kRegimeFrame, period);
        const int most = off + (int) (3600 / lowlat::Check::kEveryS) + 2;
        printf("  a change every %.0f s: %d checks with the frame time watched, %d without\n", period, on, off);
        Ok(on <= most, "a change every %.0f s: %d checks with the frame time watched, %d without (%d at most)", period, on, off, most);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// 4. A margin of the user's stays (IGDEXT_XELL_CAP=auto:<ms>)

// Simulation start -> end of 1200 frames in a row as XeLL reported them, in ms: Wuthering Waves with XeSS-FG 4x at
// night on an Arc B390, 2026-12-08 (frames 4868 to 6067 of that run's raw reports, IGDEXT_XELL_LOG=2 of the debug
// build). What matters of them here: the fastest of 64 frames in a row is not the fastest of all, so the lowest
// value of the reports falls now and then by itself (by more than 0.05 ms every 80 frames or so where nothing
// starts the frames early; less often with a margin, which holds the CPU term). Until 2026-12-08 the margin was
// held back again after each fall, for 64 frames or more: here in 361 of 3356 frames.
static const float kNightSimMs[1200] = {
    11.25f, 11.01f, 11.50f, 11.51f, 11.42f, 11.00f, 10.98f, 11.30f, 11.33f, 11.05f, 11.24f, 11.35f, 10.72f, 12.27f, 12.47f, 11.37f, 11.18f, 12.00f, 11.43f, 11.26f,
    11.16f, 10.73f, 10.91f, 12.17f, 11.10f, 11.41f, 12.00f, 11.72f, 10.77f, 11.22f, 10.92f, 11.10f, 11.80f, 11.02f, 11.48f, 12.30f, 11.49f, 12.65f, 13.48f, 11.59f,
    11.65f, 11.65f, 12.07f, 11.42f, 11.53f, 11.00f, 11.80f, 11.55f, 11.03f, 10.78f, 12.36f, 10.95f, 12.21f, 11.15f, 11.31f, 10.68f, 10.75f, 11.98f, 12.33f, 11.41f,
    11.97f, 12.05f, 12.25f, 10.74f, 11.55f, 11.26f, 12.12f, 11.00f, 11.30f, 11.37f, 10.75f, 12.28f, 11.33f, 12.39f, 11.77f, 11.17f, 11.15f, 11.17f, 11.30f, 11.16f,
    11.91f, 12.95f, 12.52f, 12.24f, 11.58f, 12.37f, 11.87f, 11.25f, 11.58f, 11.22f, 11.00f, 11.08f, 11.26f, 11.13f, 12.31f, 11.48f, 11.33f, 11.46f, 10.81f, 11.14f,
    11.17f, 11.74f, 11.31f, 12.23f, 11.93f, 12.10f, 12.65f, 11.88f, 11.64f, 11.58f, 11.38f, 12.18f, 12.23f, 11.50f, 11.00f, 11.13f, 11.71f, 11.80f, 12.30f, 11.05f,
    11.39f, 11.11f, 11.65f, 10.84f, 11.58f, 11.07f, 11.43f, 11.93f, 12.38f, 11.85f, 11.63f, 11.57f, 12.19f, 11.36f, 12.34f, 11.15f, 11.47f, 12.24f, 11.49f, 13.62f,
    11.92f, 11.14f, 11.95f, 12.53f, 11.27f, 11.91f, 11.71f, 10.92f, 12.07f, 12.51f, 11.90f, 12.85f, 12.47f, 10.91f, 11.54f, 11.91f, 11.05f, 11.78f, 11.88f, 11.63f,
    12.02f, 11.30f, 11.09f, 11.98f, 10.83f, 11.68f, 11.45f, 11.88f, 10.95f, 10.89f, 10.86f, 11.52f, 11.67f, 12.43f, 15.20f, 11.67f, 11.21f, 11.48f, 11.13f, 11.44f,
    10.88f, 11.23f, 10.84f, 11.70f, 11.02f, 12.21f, 11.58f, 11.48f, 12.00f, 11.14f, 11.84f, 11.28f, 11.32f, 12.17f, 12.21f, 11.66f, 12.06f, 11.91f, 12.81f, 11.22f,
    11.35f, 11.93f, 12.21f, 11.07f, 12.07f, 11.07f, 12.83f, 11.78f, 11.38f, 11.17f, 10.70f, 11.01f, 11.78f, 11.06f, 12.08f, 11.64f, 11.57f, 12.31f, 12.31f, 12.40f,
    12.11f, 11.94f, 11.29f, 12.17f, 11.18f, 12.23f, 11.50f, 11.57f, 11.46f, 11.82f, 11.42f, 10.65f, 11.79f, 11.87f, 11.55f, 11.35f, 11.37f, 11.58f, 11.44f, 11.81f,
    11.65f, 12.49f, 11.74f, 11.77f, 11.34f, 13.07f, 11.57f, 11.35f, 11.69f, 13.31f, 12.42f, 12.34f, 11.61f, 11.09f, 12.80f, 10.75f, 11.68f, 10.81f, 12.36f, 10.46f,
    11.44f, 11.71f, 11.98f, 12.36f, 11.96f, 11.85f, 11.19f, 11.66f, 11.48f, 11.17f, 11.86f, 11.38f, 12.13f, 10.88f, 11.99f, 10.98f, 11.78f, 10.89f, 11.11f, 11.12f,
    11.24f, 12.91f, 12.90f, 11.82f, 11.32f, 12.56f, 11.90f, 11.73f, 11.17f, 11.26f, 11.29f, 11.01f, 12.52f, 11.17f, 11.28f, 11.08f, 11.11f, 11.75f, 11.32f, 11.58f,
    10.73f, 10.59f, 13.19f, 11.39f, 11.69f, 11.16f, 11.64f, 11.86f, 12.04f, 12.28f, 12.80f, 11.38f, 11.20f, 12.28f, 11.32f, 11.47f, 12.44f, 11.21f, 12.20f, 11.52f,
    11.33f, 11.55f, 11.31f, 11.21f, 10.65f, 11.25f, 11.88f, 10.84f, 11.60f, 10.81f, 12.11f, 12.13f, 12.07f, 11.38f, 12.50f, 11.44f, 11.23f, 11.48f, 11.54f, 11.47f,
    11.62f, 11.40f, 11.28f, 11.13f, 11.63f, 11.28f, 11.76f, 11.85f, 10.91f, 11.07f, 11.22f, 10.89f, 11.38f, 12.33f, 12.45f, 11.92f, 11.61f, 11.34f, 11.55f, 11.51f,
    11.21f, 11.56f, 11.05f, 11.00f, 10.61f, 11.32f, 11.23f, 11.59f, 22.95f, 10.75f, 13.08f, 11.12f, 11.16f, 12.07f, 11.38f, 11.60f, 12.68f, 11.52f, 11.09f, 11.28f,
    10.93f, 11.44f, 11.59f, 12.20f, 11.66f, 11.26f, 11.53f, 11.20f, 12.05f, 11.27f, 11.75f, 12.45f, 11.27f, 11.17f, 11.71f, 11.28f, 11.12f, 12.10f, 11.74f, 11.51f,
    11.78f, 11.68f, 12.89f, 11.76f, 11.59f, 11.45f, 11.97f, 11.24f, 11.41f, 11.15f, 11.04f, 10.66f, 11.66f, 11.04f, 12.08f, 11.40f, 11.57f, 11.51f, 11.12f, 10.79f,
    11.02f, 12.28f, 12.22f, 12.23f, 12.19f, 11.19f, 10.87f, 11.75f, 11.00f, 11.16f, 11.80f, 11.62f, 11.72f, 11.92f, 11.28f, 11.45f, 11.16f, 11.43f, 11.70f, 10.97f,
    11.02f, 10.80f, 11.38f, 11.91f, 12.35f, 12.32f, 11.41f, 11.66f, 10.71f, 11.47f, 10.98f, 11.38f, 11.23f, 11.49f, 11.51f, 11.73f, 11.11f, 11.56f, 12.25f, 10.99f,
    11.14f, 11.44f, 10.95f, 12.20f, 10.76f, 11.10f, 12.01f, 12.01f, 12.09f, 11.98f, 11.39f, 11.42f, 12.11f, 12.01f, 11.12f, 11.26f, 11.23f, 11.74f, 13.29f, 11.75f,
    11.28f, 11.56f, 11.48f, 11.22f, 11.86f, 11.46f, 11.51f, 10.79f, 11.66f, 11.51f, 12.25f, 11.94f, 11.68f, 12.43f, 12.82f, 11.05f, 11.74f, 11.30f, 11.33f, 11.41f,
    11.93f, 11.78f, 12.37f, 10.66f, 11.27f, 11.01f, 11.75f, 12.23f, 11.38f, 11.03f, 11.23f, 11.17f, 12.26f, 12.05f, 12.43f, 11.42f, 11.48f, 11.63f, 11.68f, 11.99f,
    11.28f, 12.04f, 10.89f, 12.20f, 10.82f, 11.51f, 12.48f, 11.97f, 11.41f, 11.46f, 11.50f, 11.26f, 11.77f, 11.06f, 12.17f, 12.69f, 11.46f, 12.31f, 11.88f, 11.95f,
    11.51f, 11.82f, 12.42f, 11.83f, 12.42f, 13.03f, 12.51f, 12.84f, 12.91f, 12.87f, 13.02f, 13.92f, 12.31f, 13.51f, 12.69f, 12.23f, 12.67f, 12.79f, 12.89f, 12.92f,
    13.07f, 14.41f, 12.69f, 12.84f, 12.88f, 13.73f, 12.86f, 12.96f, 12.82f, 15.19f, 12.82f, 13.00f, 12.86f, 12.90f, 13.40f, 13.25f, 13.37f, 13.37f, 12.66f, 12.65f,
    13.52f, 12.57f, 13.25f, 13.65f, 13.16f, 13.30f, 13.61f, 13.28f, 12.84f, 13.16f, 13.46f, 12.52f, 13.30f, 13.13f, 13.16f, 12.62f, 12.94f, 13.00f, 13.46f, 12.97f,
    12.44f, 12.82f, 12.57f, 12.59f, 12.89f, 12.90f, 13.16f, 13.20f, 13.54f, 12.67f, 13.49f, 12.89f, 14.74f, 15.66f, 13.02f, 12.23f, 13.50f, 12.71f, 13.09f, 12.48f,
    12.86f, 12.71f, 12.24f, 12.18f, 13.48f, 13.09f, 13.22f, 12.50f, 13.17f, 13.23f, 13.36f, 13.08f, 13.64f, 13.12f, 13.88f, 12.85f, 13.85f, 12.69f, 13.18f, 12.63f,
    13.48f, 13.30f, 13.09f, 13.30f, 12.42f, 12.94f, 13.16f, 12.58f, 12.95f, 12.43f, 12.29f, 11.97f, 13.28f, 13.06f, 13.56f, 13.49f, 13.50f, 13.32f, 12.77f, 13.74f,
    13.39f, 13.71f, 12.68f, 12.30f, 13.12f, 12.18f, 13.02f, 12.13f, 12.89f, 11.82f, 13.93f, 11.09f, 12.11f, 12.09f, 12.67f, 12.06f, 12.61f, 11.57f, 11.56f, 11.01f,
    11.53f, 11.88f, 12.76f, 11.54f, 12.33f, 11.81f, 12.09f, 12.19f, 12.12f, 11.28f, 12.11f, 11.67f, 12.53f, 10.96f, 12.30f, 12.35f, 11.19f, 12.18f, 12.03f, 11.52f,
    10.96f, 11.62f, 11.84f, 11.52f, 11.52f, 11.50f, 11.36f, 11.23f, 10.42f, 10.99f, 11.56f, 14.11f, 12.84f, 11.13f, 10.66f, 11.76f, 10.70f, 11.43f, 11.52f, 11.40f,
    11.65f, 12.30f, 11.73f, 11.17f, 11.37f, 11.23f, 11.37f, 11.68f, 10.83f, 11.09f, 11.31f, 11.66f, 10.85f, 11.09f, 11.66f, 21.98f, 12.35f, 13.85f, 12.19f, 11.49f,
    11.17f, 12.79f, 12.46f, 11.95f, 11.89f, 12.25f, 12.14f, 11.36f, 11.35f, 10.66f, 11.42f, 10.94f, 11.70f, 11.13f, 11.50f, 11.33f, 10.90f, 11.49f, 11.98f, 11.16f,
    11.70f, 11.33f, 11.74f, 11.03f, 12.58f, 13.07f, 12.27f, 12.25f, 11.03f, 11.59f, 11.04f, 11.14f, 11.60f, 11.22f, 12.56f, 12.38f, 12.57f, 12.37f, 11.89f, 11.08f,
    11.89f, 12.00f, 12.06f, 11.18f, 12.09f, 11.30f, 12.66f, 12.99f, 14.68f, 13.91f, 12.10f, 13.67f, 11.63f, 11.68f, 12.11f, 11.42f, 11.29f, 11.65f, 11.48f, 12.15f,
    12.31f, 12.43f, 12.69f, 11.85f, 11.05f, 12.23f, 11.86f, 12.01f, 12.30f, 12.13f, 12.38f, 12.02f, 11.45f, 12.02f, 12.52f, 13.10f, 11.71f, 11.97f, 11.54f, 12.27f,
    11.54f, 11.57f, 12.85f, 11.68f, 11.95f, 11.07f, 14.64f, 11.74f, 11.43f, 11.49f, 12.77f, 12.38f, 12.35f, 11.36f, 11.82f, 11.54f, 11.88f, 11.53f, 12.49f, 12.10f,
    12.16f, 14.88f, 13.28f, 11.93f, 12.48f, 11.53f, 11.65f, 11.50f, 12.17f, 12.75f, 11.84f, 11.90f, 12.01f, 12.07f, 13.04f, 12.71f, 12.24f, 12.51f, 11.79f, 11.51f,
    11.31f, 19.92f, 13.52f, 11.79f, 12.16f, 11.80f, 12.43f, 18.84f, 11.60f, 12.08f, 11.89f, 11.31f, 13.20f, 12.72f, 13.23f, 11.90f, 13.50f, 12.34f, 12.68f, 12.15f,
    12.08f, 11.87f, 11.17f, 11.86f, 11.11f, 11.81f, 12.51f, 11.98f, 11.19f, 10.91f, 11.71f, 12.08f, 11.38f, 11.08f, 11.69f, 11.96f, 11.28f, 12.83f, 11.88f, 12.28f,
    11.13f, 11.03f, 12.62f, 10.97f, 12.48f, 12.88f, 12.27f, 11.42f, 11.52f, 11.09f, 12.06f, 11.30f, 11.04f, 11.63f, 11.64f, 11.94f, 11.33f, 11.37f, 12.09f, 11.45f,
    12.73f, 12.58f, 13.14f, 11.25f, 10.99f, 11.56f, 12.22f, 11.89f, 11.90f, 11.47f, 12.30f, 11.04f, 11.53f, 11.60f, 12.13f, 12.50f, 11.28f, 12.13f, 11.31f, 11.43f,
    11.42f, 12.59f, 12.85f, 12.87f, 11.78f, 11.53f, 12.26f, 11.71f, 12.01f, 11.87f, 11.66f, 11.47f, 11.84f, 12.19f, 11.62f, 11.76f, 12.33f, 11.44f, 12.81f, 11.03f,
    11.30f, 11.72f, 11.48f, 11.61f, 12.44f, 12.29f, 12.84f, 12.53f, 12.07f, 12.15f, 11.47f, 11.42f, 11.44f, 11.59f, 11.87f, 11.49f, 11.85f, 11.64f, 12.36f, 12.00f,
    11.56f, 11.44f, 12.28f, 11.95f, 11.82f, 11.09f, 12.08f, 11.79f, 12.81f, 11.67f, 12.35f, 12.44f, 12.28f, 11.75f, 11.73f, 12.85f, 12.11f, 12.40f, 12.66f, 12.03f,
    14.10f, 12.35f, 12.31f, 11.27f, 12.08f, 11.44f, 12.00f, 11.86f, 11.83f, 12.42f, 12.99f, 12.52f, 12.74f, 11.92f, 12.61f, 11.19f, 11.50f, 11.65f, 12.04f, 12.11f,
    11.96f, 12.06f, 13.51f, 11.58f, 12.23f, 12.88f, 12.01f, 11.54f, 11.03f, 11.12f, 11.54f, 12.19f, 12.19f, 12.69f, 12.09f, 11.27f, 11.06f, 11.69f, 11.34f, 11.58f,
    11.10f, 11.89f, 11.45f, 11.17f, 11.73f, 11.73f, 12.15f, 12.33f, 11.41f, 11.68f, 11.56f, 11.23f, 11.58f, 12.24f, 13.16f, 12.44f, 12.11f, 12.32f, 11.91f, 11.64f,
    11.56f, 12.04f, 12.33f, 12.19f, 11.94f, 11.32f, 12.36f, 11.33f, 11.86f, 11.60f, 11.34f, 11.13f, 12.16f, 11.44f, 11.79f, 11.01f, 12.17f, 12.44f, 11.89f, 12.74f,
    11.55f, 11.30f, 11.79f, 11.79f, 11.65f, 11.68f, 11.66f, 12.08f, 11.86f, 11.53f, 11.31f, 11.56f, 11.46f, 13.62f, 11.40f, 12.65f, 12.96f, 12.49f, 12.54f, 12.21f,
    13.15f, 12.95f, 13.90f, 13.42f, 13.08f, 12.71f, 13.76f, 12.63f, 13.01f, 11.95f, 12.82f, 12.67f, 13.01f, 12.70f, 14.31f, 12.93f, 13.16f, 12.88f, 13.38f, 13.26f,
    12.29f, 12.84f, 12.98f, 13.16f, 13.31f, 13.10f, 13.36f, 12.81f, 14.25f, 13.22f, 13.06f, 11.85f, 12.61f, 12.47f, 12.79f, 12.77f, 13.85f, 12.27f, 13.66f, 13.79f,
    13.30f, 14.28f, 12.97f, 13.32f, 12.94f, 13.36f, 13.81f, 13.48f, 13.17f, 13.37f, 13.25f, 13.67f, 13.43f, 12.81f, 12.77f, 11.98f, 12.92f, 13.04f, 13.03f, 12.05f,
    13.44f, 12.45f, 13.81f, 12.84f, 13.51f, 13.12f, 13.70f, 12.47f, 13.18f, 13.68f, 13.73f, 13.31f, 13.57f, 13.36f, 14.70f, 12.80f, 13.42f, 13.72f, 12.47f, 11.86f,
    13.04f, 12.93f, 12.92f, 13.12f, 13.54f, 13.12f, 13.71f, 13.11f, 12.86f, 13.16f, 12.24f, 12.99f, 12.83f, 13.99f, 12.70f, 12.85f, 12.85f, 12.98f, 13.09f, 12.60f,
};

static void MarginStays()
{
    printf("a margin stays\n");
    Game game = Night(31);
    game.table = kNightSimMs; game.tableN = (int) (sizeof(kNightSimMs) / sizeof(kNightSimMs[0]));
    NewPace pace;
    pace.p.chk.on = false; pace.p.marginMs = 2;
    // as Play, and what each frame was started with
    std::vector<std::string> lines;
    g_log = &lines;
    XellFrameReport r[64];
    const int kFrames = 3600;
    int released = -1, after = 0, without = 0, falls = 0;
    double had = 0;
    for (int i = 0; i < kFrames; ++i)
    {
        const double now = game.Call();
        const uint32_t id = game.next;
        g_logAt = now / 1000.0;
        game.Reports(now, r);
        const double wait = pace.Step(Game::Ns(now), r, id, true);
        game.Start(wait);
        if (released < 0)
        {
            for (const std::string& l : lines) if (strstr(l.c_str(), "the CPU time is")) released = i;
        }
        else
        {
            // (a frame that waits at all starts as much earlier as the pacer means it to)
            const AutoPace::Started& s = pace.p.ring[id % AutoPace::kRing];
            if (wait > 0 && s.id == id) { ++after; if (s.early < pace.p.marginMs - 0.01) ++without; }
            if (pace.p.lastCpu < had - 0.05) ++falls;
        }
        had = pace.p.lastCpu;
    }
    g_log = nullptr;
    int said = 0;
    for (const std::string& l : lines)
        if (strstr(l.c_str(), "the CPU time is") && ++said <= 3) printf("    %s\n", l.c_str());
    printf("  auto:2 with a real game's simulation times: the margin came at frame %d; after that the CPU term fell %d times in %d frames, the line came %d "
           "times in all, and %d of %d frames that waited started without the margin\n", released, falls, kFrames - released - 1, said, without, after);
    Ok(released > 0 && after > 2000, "the margin comes (frame %d, %d frames with a wait after it)", released, after);
    Ok(falls >= 4, "the lowest CPU time of the reports falls now and then by itself (%d times)", falls);
    Ok(said == 1, "the margin is released once (its line came %d times)", said);
    Ok(without == 0, "... and every frame after that starts with it (%d of %d started without)", without, after);
}

// ---------------------------------------------------------------------------------------------------------------
// 5. the time inside Present

static Game Fg4x(uint64_t seed)
{
    // Wuthering Waves 4x on an Arc B390 at 22 W, 2026-12-16: a frame of 28.6 ms on the GPU's clock; the render thread
    // calls Present about 19 ms after it took the frame, and the call takes 9 ms in the median, 6.2 to 7.4 ms and
    // more in four frames of five, and 1.8 ms when it does not stand. With vkd3d-proton's queue profile on (a frame
    // of 30.8 ms, 5.6 ms inside Present) the GPU had the frame's lists 9.7 ms and more before it needed them: about
    // 4 ms are left once the call no longer stands
    Game g(seed);
    g.cpu = 10.7; g.jitter = 1.2; g.stage = 28.6; g.spread = 1.0; g.work = 18.4; g.workSpread = 2.4; g.slack = 4.0; g.own = 1.8;
    return g;
}

static void InsidePresent()
{
    printf("the time inside Present\n");
    const int n = 24000, from = 12000;
    NewPace off;
    off.p.late = false; off.p.genFrames = 3;
    Game g0 = Fg4x(51);
    const Run a = Play(g0, off, n);
    NewPace on;
    on.p.genFrames = 3;
    Game g1 = Fg4x(51);
    const Run b = Play(g1, on, n);
    Show("frames start as before", a, from, n);
    Show("frames start later by the time in Present", b, from, n);
    Lines(b, "inside Present", 3);
    const double la = a.Mean(from, n, &Frame::latency), lb = b.Mean(from, n, &Frame::latency);
    const double ia = a.Mean(from, n, &Frame::interval), ib = b.Mean(from, n, &Frame::interval);
    Ok(la - lb > 2.5 && la - lb < 6.5, "the latency is %.2f ms with it and %.2f ms without: %.2f ms less, 2.5 to 6.5 expected", lb, la, la - lb);
    Ok(ib < ia * 1.003, "the frame time is %.3f ms with it and %.3f ms without", ib, ia);
    // ... and it stops where four frames of five still stand: the call's own 1.8 ms are not time to take off (a
    // target below them was never reached, and the term grew to its ceiling of 30 % of the frame, 8.6 ms)
    Ok(on.p.lateMs > 2.0 && on.p.lateMs < 6.5 && on.p.inPresentFloor > 1.7 && on.p.inPresentFloor < 2.3,
       "the frames start %.2f ms later at the end; a Present that does not stand is taken for %.2f ms", on.p.lateMs, on.p.inPresentFloor);
    Ok(off.p.lateMs == 0, "switched off, the frames start %.2f ms later", off.p.lateMs);

    // a heavier scene for the render thread from frame 12000 on: it needs the whole frame and its Present no longer
    // stands. What the frames started later comes back, and the GPU does not run dry for longer than with the
    // old start (a frame time of the CPU's making is the same in both)
    auto heavy = [](Game& g) { g.work = 28.2; };
    NewPace on2, off2;
    on2.p.genFrames = off2.p.genFrames = 3;
    off2.p.late = false;
    Game g2 = Fg4x(52), g3 = Fg4x(52);
    const Run c = Play(g2, on2, n, { { 12000, heavy } });
    const Run d = Play(g3, off2, n, { { 12000, heavy } });
    Show("a scene whose render thread needs the frame", c, 12600, n);
    Show("... with the frames started as before", d, 12600, n);
    Ok(on2.p.lateMs < 1.0, "the frames still start %.2f ms later in that scene", on2.p.lateMs);
    Ok(c.Mean(12600, n, &Frame::interval) < d.Mean(12600, n, &Frame::interval) * 1.005, "the frame time in that scene is %.3f ms with it and %.3f ms without",
       c.Mean(12600, n, &Frame::interval), d.Mean(12600, n, &Frame::interval));
    Ok(c.Mean(12000, 12600, &Frame::interval) < d.Mean(12000, 12600, &Frame::interval) * 1.02, "the 600 frames after the change take %.3f ms with it and %.3f ms without",
       c.Mean(12000, 12600, &Frame::interval), d.Mean(12000, 12600, &Frame::interval));

    // reports without a present start: every wait as before
    NewPace x, y;
    x.p.genFrames = y.p.genFrames = 3;
    y.p.late = false;
    const Run e = Play(Night(53), x, 12000), f = Play(Night(53), y, 12000);
    Ok(e.hash == f.hash && x.p.lateMs == 0, "a game without present starts in its reports waits otherwise with the switch on");
    // below 4x (two generated frames): the same game as above waits as with the switch off
    NewPace z;
    z.p.genFrames = 2;
    Game g4 = Fg4x(51);
    const Run h = Play(g4, z, n);
    Ok(h.hash == a.hash && z.p.lateMs == 0, "at 3x the frames start %.2f ms later, and the waits are%s those with the switch off", z.p.lateMs, h.hash == a.hash ? "" : " not");
}

// 6. the display's rate

static void DisplayRate()
{
    printf("the display's rate\n");
    // a game at 4x whose GPU makes a frame in 23 ms: 174 images a second for a display of 144 Hz
    auto game = [](uint64_t seed) { Game g = Fg4x(seed); g.stage = 23.0; g.work = 14.0; return g; };
    const int n = 12000, from = 6000;
    NewPace none, at144, at300;
    none.p.genFrames = at144.p.genFrames = at300.p.genFrames = 3;
    at144.p.capHz = 144; at300.p.capHz = 300;
    const Run a = Play(game(61), none, n), b = Play(game(61), at144, n), c = Play(game(61), at300, n);
    Show("no rate", a, from, n);
    Show("144 images a second", b, from, n);
    Lines(b, "images a second", 2);
    const double ia = a.Mean(from, n, &Frame::interval), ib = b.Mean(from, n, &Frame::interval);
    const double la = a.Mean(from, n, &Frame::latency), lb = b.Mean(from, n, &Frame::latency);
    const double want = 4 * 1000.0 / 144 * AutoPace::kCapOver;
    Ok(ia < 23.6, "without a rate the frame time is the GPU's: %.3f ms", ia);
    Ok(fabs(ib - want) < 0.05, "at 144 Hz a frame of 4 images takes %.3f ms, %.3f expected (%.1f images a second)", ib, want, 4000.0 / ib);
    Ok(lb < la - 1.0, "the latency is %.2f ms under the rate and %.2f ms without: nothing queues in front of a GPU that waits", lb, la);
    const double ic = c.Mean(from, n, &Frame::interval), lc = c.Mean(from, n, &Frame::latency);
    Ok(fabs(ic - ia) < 0.02 && fabs(lc - la) < 0.3, "a rate the game does not reach (300 Hz): a frame takes %.3f ms and the latency is %.2f ms, as without (%.3f and %.2f)",
       ic, lc, ia, la);
    // the rate goes: the frames are the GPU's again
    NewPace back;
    back.p.genFrames = 3; back.p.capHz = 144;
    Game g = game(62);
    Run d; g_log = &d.log;
    {
        XellFrameReport r[64]; double lastE = 0, sum = 0; int cnt = 0;
        for (int i = 0; i < n; ++i)
        {
            if (i == from) back.p.capHz = 0;
            const double now = g.Call(); const uint32_t id = g.next;
            g_logAt = now / 1000.0; g.Reports(now, r);
            g.Start(back.Step(Game::Ns(now), r, id, true));
            if (i >= from + 3000 && lastE) { sum += g.prE[id % Game::N] - lastE; ++cnt; }
            lastE = g.prE[id % Game::N];
        }
        g_log = nullptr;
        Ok(cnt && sum / cnt < 23.8, "3000 frames after the rate was taken away a frame takes %.3f ms again", cnt ? sum / cnt : 0.0);
    }
}

// 7. the GPU's side

static Game GpuQueue(uint64_t seed)
{
    // Wuthering Waves 4x on an Arc B390 at 22 W as the GPU's side saw it (2026-12-16): a frame of 31 ms on the GPU,
    // 23 for the game's own work and 8 for XeSS-FG's; XeSS-FG lets Present return 8 ms after the GPU has finished the
    // frame before. The render thread hands the first work to the queue 9.5 ms after it took the frame (13.6 ms
    // before the GPU is free for it) and calls Present 24 ms after it took it, 7 ms before it can return; the call
    // takes 1.8 ms when it does not stand.
    // Its own work goes to the queue in three submissions over 13 ms, and the first is light for the GPU (3 ms of the
    // 23): with the first work alone in time, the second came after the GPU was through with the first.
    Game g(seed);
    g.cpu = 10.7; g.jitter = 1.2; g.stage = 31.0; g.work = 24.0; g.workSpread = 1.5; g.own = 1.8;
    g.gpu = 23.0; g.fgGpu = 8.0; g.submit = 9.5; g.relAfter = 8.0;
    g.listShare[0] = 3.0 / 23; g.listShare[1] = 13.0 / 23; g.listShare[2] = 7.0 / 23; g.listAt[1] = 7.0; g.listAt[2] = 13.0;
    // the frames before the first one that is simulated: the GPU's clock behind the Presents'
    for (uint32_t f = Game::kFirst; f < g.next; ++f)
    {
        g.gDone[f % Game::N] = g.prE[f % Game::N] + 23.0; g.gOwn[f % Game::N] = g.gDone[f % Game::N] - g.fgGpu;
        g.prS[f % Game::N] = g.prE[f % Game::N] - 7.0; g.gFg[f % Game::N] = g.prS[f % Game::N] + 0.3; g.gFirst[f % Game::N] = g.prS[f % Game::N] - 14.5;
    }
    return g;
}

static void GpuSide()
{
    printf("the GPU's side\n");
    const int n = 24000, from = 12000;
    // the time inside Present is on in all of them (4x): the rule comes on top of it. The check is the one that takes
    // the wait away (IGDEXT_XELL_CHECK=ab, which writes the direct reading next to it and changes no wait; section 8
    // has the direct reading, the default where the GPU's side is watched)
    NewPace off, on, logOnly;
    off.p.genFrames = on.p.genFrames = logOnly.p.genFrames = 3;
    on.p.gpu = 1; logOnly.p.gpu = 2;
    on.p.chk.direct = logOnly.p.chk.direct = 2;
    Game g0 = GpuQueue(71), g1 = GpuQueue(71), g2 = GpuQueue(71);
    const Run a = Play(g0, off, n), b = Play(g1, on, n), c = Play(g2, logOnly, n);
    Show("frames start as before", a, from, n);
    Show("frames start no sooner than the GPU's side says", b, from, n);
    Lines(b, "the GPU's side", 3);
    Lines(b, "is kept", 2);
    const double la = a.Mean(from, n, &Frame::gpuLat), lb = b.Mean(from, n, &Frame::gpuLat);
    const double ia = a.Mean(from, n, &Frame::gpuInterval), ib = b.Mean(from, n, &Frame::gpuInterval);
    const double pa = a.Mean(from, n, &Frame::latency), pb = b.Mean(from, n, &Frame::latency);
    Ok(la - lb > 3.0 && la - lb < 10.0, "start -> GPU done is %.2f ms with it and %.2f ms without: %.2f ms less, 3 to 10 expected", lb, la, la - lb);
    Ok(ib < ia * 1.003, "the GPU finishes a frame every %.3f ms with it and every %.3f ms without", ib, ia);
    const double wa = a.f[n - 1].gpuIdle - a.f[from].gpuIdle, wb = b.f[n - 1].gpuIdle - b.f[from].gpuIdle;
    Ok(wb < wa + 0.0015 * (n - from) * 31.0, "the GPU waited %.0f ms for work in %d frames with it and %.0f ms without", wb, n - from, wa);
    Ok(on.p.gpuMidN >= 100, "%d sampled frames told what the submissions in between ask for", on.p.gpuMidN);
    Ok(pb < pa, "start -> present end is %.2f ms with it and %.2f ms without", pb, pa);
    Ok(on.p.gpuAdaptMs < 2.0, "the rule keeps %.2f ms more than its %.1f ms in the queue at the end", on.p.gpuAdaptMs, AutoPace::kGpuKeepMs);
    Ok(b.Count("does not lower the latency") == 0 && b.Count("costs frame time") == 0 && b.Count("the GPU's side in it") == 0,
       "the check: %d times kept, %d times no gain, %d times a cost, %d times against the GPU's side", b.Count("is kept"), b.Count("does not lower the latency"),
       b.Count("costs frame time"), b.Count("the GPU's side in it"));
    // measured only: every wait as without
    Ok(c.hash == a.hash && logOnly.p.gpuMoreMs == 0, "measured only, the waits are%s those without it", c.hash == a.hash ? "" : " not");

    // a game whose work reaches an idle GPU (it needs 12 + 4 ms for what the render thread makes in 26): the rule
    // gives no later start, and every wait is as without it
    auto idle = [](uint64_t seed) { Game g = GpuQueue(seed); g.gpu = 12.0; g.fgGpu = 4.0; return g; };
    NewPace x, y;
    x.p.genFrames = y.p.genFrames = 3;
    y.p.gpu = 1;
    y.p.chk.direct = 2;
    Game g3 = idle(72), g4 = idle(72);
    const Run d = Play(g3, x, 12000), e = Play(g4, y, 12000);
    Ok(e.hash == d.hash && y.p.gpuMoreMs == 0, "a game whose work reaches an idle GPU: the waits are%s those without it", e.hash == d.hash ? "" : " not");

    // the scene gets heavier for the render thread from frame 12000 on (33 ms from where it takes a frame to its
    // Present: it is the limit now, and the GPU idles before XeSS-FG's work comes): the later start goes, and the
    // frames are no longer than with the old start
    auto heavy = [](Game& g) { g.work = 33.0; g.submit = 12.0; };
    NewPace on2, off2;
    on2.p.genFrames = off2.p.genFrames = 3;
    on2.p.gpu = 1;
    on2.p.chk.direct = 2;
    Game g5 = GpuQueue(73), g6 = GpuQueue(73);
    const Run f = Play(g5, on2, n, { { 12000, heavy } }), h = Play(g6, off2, n, { { 12000, heavy } });
    Show("a scene whose render thread is the limit", f, 12600, n);
    Show("... with the frames started as before", h, 12600, n);
    Ok(f.Mean(12600, n, &Frame::gpuInterval) < h.Mean(12600, n, &Frame::gpuInterval) * 1.005, "a frame takes %.3f ms in that scene with it and %.3f ms without",
       f.Mean(12600, n, &Frame::gpuInterval), h.Mean(12600, n, &Frame::gpuInterval));
    Ok(f.Mean(12000, 12600, &Frame::gpuInterval) < h.Mean(12000, 12600, &Frame::gpuInterval) * 1.02, "the 600 frames after the change take %.3f ms with it and %.3f ms without",
       f.Mean(12000, 12600, &Frame::gpuInterval), h.Mean(12000, 12600, &Frame::gpuInterval));
    Ok(f.Mean(from - 3000, from, &Frame::more) > 1.0 && f.Mean(12600, n, &Frame::more) < 0.02,
       "the frames started %.2f ms later for the GPU's side before that scene and %.3f ms later in it", f.Mean(from - 3000, from, &Frame::more),
       f.Mean(12600, n, &Frame::more));

    // the later start costs frame time that the GPU's side cannot see: the GPU can begin with a submission only 5 ms
    // after it was made. The rule holds each submission 1.5 ms in front of the GPU by its stamps, the GPU waits
    // 3.5 ms a frame, and the check's verdict goes to the rule: the wait is as without it, and is not cut. The check
    // needs a steady frame time for a verdict, and this rule makes it unsteady: it is back in the waits for a minute
    // or two each time, with twice as long a time off after each verdict.
    auto blind = [](uint64_t seed) { Game g = GpuQueue(seed); g.hidden = 5.0; return g; };
    NewPace on3, off3;
    on3.p.genFrames = off3.p.genFrames = 3;
    on3.p.gpu = 1;
    on3.p.chk.direct = 2;
    Game g7 = blind(74), g8 = blind(74);
    const Run k = Play(g7, on3, n), l = Play(g8, off3, n);
    Show("a later start that costs what the stamps do not show", k, from, n);
    Show("... with the frames started as before", l, from, n);
    Lines(k, "the GPU's side in it", 3);
    int in = 0;
    for (int i = from; i < n; ++i) in += k.f[i].more > 0;
    Ok(k.Count("the GPU's side in it") >= 2 && k.Count("the GPU's side in it") <= 8, "the check's verdict went to the GPU's side %d times", k.Count("the GPU's side in it"));
    Ok(on3.p.chk.shortMs == 0 && on3.p.chk.fails == 0 && on3.p.chk.state != lowlat::Check::Off && k.Mean(0, n, &Frame::cut) == 0,
       "the wait itself: cut by %.1f ms at the end and by %.3f ms in the mean of all frames, %d times off", on3.p.chk.shortMs, k.Mean(0, n, &Frame::cut),
       on3.p.chk.fails);
    Ok(in * 2 < n - from, "%d of %d frames started later for the GPU's side in the second half", in, n - from);
    Ok(k.Mean(from, n, &Frame::gpuInterval) < l.Mean(from, n, &Frame::gpuInterval) * 1.03, "a frame takes %.3f ms there with it and %.3f ms without",
       k.Mean(from, n, &Frame::gpuInterval), l.Mean(from, n, &Frame::gpuInterval));
    Ok(k.Mean(from, n, &Frame::gpuLat) < l.Mean(from, n, &Frame::gpuLat) + 1.5, "start -> GPU done is %.2f ms there with it and %.2f ms without",
       k.Mean(from, n, &Frame::gpuLat), l.Mean(from, n, &Frame::gpuLat));
}

// ---------------------------------------------------------------------------------------------------------------
// 8. the check's direct reading (common/lowlat_check.h, "The direct reading"; AutoPace.h, DirectFrames)

// a window line of the direct reading ("low latency: direct ..."), as the deck's logs have it
struct WinLine
{
    double t = 0, wait = 0, cost = 0, before = 0, inside = -1, gain = 0;
    double noise = 0, frame = 0, halves = 0, halvesNoise = 0, prev = 0, prevNoise = 0;   // the noise figures the verdict weighed
    int frames = 0, counted = 0, noWait = 0, cap = 0, cpu = 0, paced = 0, noData = 0;
    bool ab = false;
    std::string what;
};
static double After(const char* s, const char* key)
{
    const char* p = strstr(s, key);
    return p ? atof(p + strlen(key)) : -1e9;
}
static std::vector<WinLine> WinLines(const std::vector<std::string>& log)
{
    std::vector<WinLine> v;
    for (const std::string& l : log)
    {
        const char* s = l.c_str();
        const char* q = strstr(s, " ms; ");
        if (!strstr(s, "low latency: direct") || !q) continue;
        WinLine w;
        w.t = atof(s);
        w.ab = strstr(s, "direct (ab)") != nullptr;
        w.wait = After(s, ": wait "); w.cost = After(s, "GPU idle for it "); w.before = After(s, "(before the work "); w.gain = After(s, "gain ");
        const char* in = strstr(s, "inside it ");
        w.inside = in && in[10] >= '0' && in[10] <= '9' ? atof(in + 10) : -1;
        w.noise = After(s, "), noise ");
        if (const char* fr = strstr(s, "; frame "))
        {
            w.frame = atof(fr + 8);
            w.halves = After(fr, "halves "); w.halvesNoise = After(strstr(fr, "halves "), "(noise ");
            const char* pv = strstr(fr, "the window before ");
            if (pv) { w.prev = After(pv, "before "); w.prevNoise = After(pv, "(noise "); }
        }
        // "<n> frames: <n> counted, <n> no wait, <n> cap, <n> cpu, <n> paced, <n> no data"
        w.frames = atoi(q + 5); w.counted = (int) After(q, " frames: "); w.noWait = (int) After(q, " counted, "); w.cap = (int) After(q, " no wait, ");
        w.cpu = (int) After(q, " cap, "); w.paced = (int) After(q, " cpu, "); w.noData = (int) After(q, " paced, ");
        if (const char* o = strstr(s, "-> ")) w.what = o + 3;
        v.push_back(w);
    }
    return v;
}
// the window lines from `from` to `to` (s of the run's clock): their frames and left-out frames, summed
static WinLine Sum(const std::vector<WinLine>& v, double from, double to)   // figures: the mean of the windows with counted frames
{
    WinLine s;
    s.inside = 0;
    int n = 0;
    for (const WinLine& w : v)
    {
        if (w.t < from || w.t >= to) continue;
        s.frames += w.frames; s.counted += w.counted; s.noWait += w.noWait; s.cap += w.cap; s.cpu += w.cpu; s.paced += w.paced; s.noData += w.noData;
        if (w.counted) { s.wait += w.wait; s.cost += w.cost; s.gain += w.gain; s.before += w.before; s.inside += std::max(0.0, w.inside); ++n; }
    }
    if (n) { s.wait /= n; s.cost /= n; s.gain /= n; s.before /= n; s.inside /= n; }
    return s;
}
static void ShowWin(const char* name, const WinLine& s)
{
    printf("    %-42s %5d frames: %5d counted (wait %.2f ms, cost %.2f ms, before the work %.2f, gain %.2f ms), left out %d no wait, %d cap, %d cpu, "
           "%d paced, %d no data\n", name, s.frames, s.counted, s.wait, s.cost, s.before, s.gain, s.noWait, s.cap, s.cpu, s.paced, s.noData);
}
static double T0(const Run& r) { return r.f.empty() ? 0 : r.f[0].t; }
static int CountFrom(const Run& r, const char* text, double from)   // the log lines with this text from the time `from` (s) on
{
    int n = 0;
    for (const std::string& l : r.log) n += atof(l.c_str()) >= from && strstr(l.c_str(), text) != nullptr;
    return n;
}

// 8a. The rule for one frame: lowlat::Idle, Attribute, FromHold, on pieces made by hand
static void DirectRule()
{
    printf("the direct reading: the rule for one frame\n");
    using lowlat::Direct; using lowlat::Piece;
    // (1) the GPU got free at 0 and the frame's work came at 2 (20 ms, then XeSS-FG's 8 ms at 18): the wait of 5 ms put
    // it off by all of it: the 2 ms the GPU waited are the wait's
    const Piece late[2] = { { 2.0, 20.0 }, { 18.0, 8.0 } };
    Direct d = lowlat::Attribute(5.0, 5.0, late, 2, 0, nullptr, 0);
    Ok(d.why == Direct::Counted && std::abs(d.costMs - 2.0) < 1e-9 && d.midMs < 0 && std::abs(d.roomMs + 2.0) < 1e-9,
       "a frame whose work came 2 ms after the GPU got free, put off by 5 ms: %d, cost %.3f ms, mid %.3f, room %.3f", d.why, d.costMs, d.midMs, d.roomMs);
    // ... put off by 1.2 ms only (the render thread would have taken it no sooner): the GPU would still have waited
    // 0.8 ms, more than kIdleMs: not the GPU's pace
    d = lowlat::Attribute(5.0, 1.2, late, 2, 0, nullptr, 0);
    Ok(d.why == Direct::Paced, "the same frame put off by 1.2 ms only: %d (paced expected)", d.why);
    // (2) the work stood 1.5 ms in the queue: no cost, the wait was queue time
    const Piece early[2] = { { -1.5, 20.0 }, { 14.0, 8.0 } };
    d = lowlat::Attribute(6.0, 6.0, early, 2, 0, nullptr, 0);
    Ok(d.why == Direct::Counted && d.costMs == 0 && std::abs(d.roomMs - 1.5) < 1e-9, "a frame whose work stood 1.5 ms in the queue: %d, cost %.3f, room %.3f",
       d.why, d.costMs, d.roomMs);
    // (6) a sampled frame of Wuthering Waves' kind: a light first piece in time, the second 7 ms after it, so the GPU
    // waits 3 ms in the middle of the frame; seen as an unsampled frame (two pieces) nothing is missing
    const Piece subs[4] = { { -1.0, 3.0 }, { 6.0, 13.0 }, { 12.0, 7.0 }, { 13.8, 8.0 } };   // done: 3, 19, 26, 34
    const Piece two[2] = { { -1.0, 26.0 }, { 13.8, 8.0 } };
    d = lowlat::Attribute(8.0, 8.0, subs, 4, 0, two, 2);
    Ok(d.why == Direct::Counted && std::abs(d.costMs) < 1e-9 && std::abs(d.midMs - 3.0) < 1e-9 && std::abs(d.roomMs + 3.0) < 1e-9,
       "a sampled frame whose second piece came 3 ms late: %d, before the work %.3f ms, in the middle %.3f ms, room %.3f", d.why, d.costMs, d.midMs, d.roomMs);
    d = lowlat::Attribute(8.0, 8.0, two, 2, 0, nullptr, 0);
    Ok(d.why == Direct::Counted && d.costMs == 0 && d.midMs < 0, "the same frame unsampled: cost %.3f ms (the middle is not seen)", d.costMs);
    double room = 0;
    Ok(std::abs(lowlat::Idle(subs, 4, 0, 0, &room) - 3.0) < 1e-9 && std::abs(lowlat::Idle(subs, 4, 0, 3.0, nullptr)) < 1e-9,
       "the sampled frame's idle: %.3f ms as it was, %.3f ms 3 ms earlier", lowlat::Idle(subs, 4, 0, 0, nullptr), lowlat::Idle(subs, 4, 0, 3.0, nullptr));
    // a frame the wait did not put off (it waited for the render thread): queue time, whatever the GPU did
    d = lowlat::Attribute(8.0, 0.0, late, 2, 0, nullptr, 0);
    Ok(d.why == Direct::Counted && d.costMs == 0, "a frame that waited for the render thread: cost %.3f ms", d.costMs);
    // the FSR routes (no render thread seen): the hold, the first work's gap, held up in front of Present
    d = lowlat::FromHold(4.0, 2.0, 0.0, 2.5);
    Ok(d.why == Direct::Counted && std::abs(d.costMs - 2.0) < 1e-9, "FSR: a hold of 4 ms, the first work 2 ms after the GPU got free: %d, cost %.3f", d.why, d.costMs);
    d = lowlat::FromHold(4.0, -3.0, 0.0, 2.5);
    Ok(d.why == Direct::Counted && d.costMs == 0 && std::abs(d.roomMs - 3.0) < 1e-9, "FSR: the first work 3 ms before: %d, cost %.3f, room %.3f", d.why, d.costMs, d.roomMs);
    d = lowlat::FromHold(4.0, 6.0, 0.0, 2.5);
    Ok(d.why == Direct::Cpu, "FSR: the first work 6 ms after the GPU got free with a hold of 4, not held up in front of Present: %d (cpu)", d.why);
    d = lowlat::FromHold(4.0, 6.0, 5.0, 2.5);
    Ok(d.why == Direct::Paced, "FSR: ... held up 5 ms in front of Present: %d (paced)", d.why);
    d = lowlat::FromHold(4.0, 2.0, 3.0, 2.5);
    Ok(d.why == Direct::Paced, "FSR: the first work 2 ms after the GPU got free, but held up 3 ms in front of Present (a release not the GPU's): %d (paced)", d.why);
    d = lowlat::FromHold(0.1, 6.0, 0.0, 2.5);
    Ok(d.why == Direct::NoWait, "FSR: no hold: %d (no wait)", d.why);
}

// 8b. The check's verdicts from readings made by hand (40 frames a second)
struct HandCheck
{
    lowlat::Check c;
    std::vector<std::string> log;
    double t = 100;
    int offs = 0;   // frames the check did not allow the wait in
    bool may = true;
    // the frames' times: frameMs, give or take frameSd (normal, one frame from the next); a frame with the wait in it
    // takes waitCostMs more (for the check that takes the wait away). The readings' cost: costMs as given, or, with
    // idleShare > 0, a share of the frames idles (an exponential of idleMs on average) and the others do not
    double frameMs = 25.0, frameSd = 0, waitCostMs = 0, idleShare = 0, idleMs = 0;
    bool allLines = false;   // every window's line (the check writes every tenth after 200)
    Rng rng{ 77 };
    // frames with the reading d (wait d.waitMs) each; every `odd`-th one (> 0) with the cost oddMs instead. A frame
    // without the wait has none and 10 ms more latency (for the check that takes the wait away)
    void Frames(int n, lowlat::Direct d, int odd = 0, double oddMs = 0, bool readings = true)
    {
        g_log = &log;
        for (int i = 0; i < n; ++i)
        {
            g_logAt = t;
            lowlat::Direct e = d;
            if (odd > 0 && i % odd == odd - 1) e.costMs = oddMs;
            if (idleShare > 0) e.costMs = rng.Uniform() < idleShare ? rng.Exp(idleMs) : 0.0;
            if (readings) c.Add(t, e);
            if (allLines) c.saidWin = 0;
            const double dt = std::max(1.0, frameMs + frameSd * rng.Normal()) + (may && d.waitMs > 0 ? waitCostMs : 0.0);
            may = c.Frame(t, dt, may ? d.waitMs : 0.0, may ? 40.0 : 50.0, true, Log);
            if (!may) ++offs;
            t += dt / 1000;
        }
        g_log = nullptr;
    }
    // frames with the reading d until the window under way (or the next one, where none is) has had its verdict
    void OneWindow(lowlat::Direct d)
    {
        if (c.win.from < 0) Frames(1, d);
        const double from = c.win.from;
        for (int i = 0; i < 1000 && c.win.from == from; ++i) Frames(1, d);
    }
    int Count(const char* text) const { int n = 0; for (const std::string& l : log) n += strstr(l.c_str(), text) != nullptr; return n; }
};
static lowlat::Direct Reading(int why, double waitMs, double costMs, double midMs = -1, double roomMs = 1.0)
{
    lowlat::Direct d; d.why = why; d.waitMs = waitMs; d.costMs = costMs; d.midMs = midMs; d.roomMs = roomMs; return d;
}

static void DirectVerdicts()
{
    printf("the direct reading: the check's verdicts\n");
    using lowlat::Direct;
    // (the reading begins at the first frame: kDirectFirstS = 10 s, 400 frames, without a verdict)
    {
        HandCheck h;   // a wait that costs nothing: kept, said once
        h.Frames(800, Reading(Direct::Counted, 10.0, 0.0));
        Ok(h.Count("is kept (direct)") == 1 && h.c.shortMs == 0 && h.c.state == lowlat::Check::Run && h.offs == 0 && h.Count("direct, 1.5 s") >= 10,
           "a wait that costs nothing: kept %d times in the log, cut %.2f, %d frames without the wait, %d window lines", h.Count("is kept (direct)"), h.c.shortMs, h.offs,
           h.Count("direct, 1.5 s"));
    }
    {
        HandCheck h;   // 1 ms a frame: nothing while the pacer settles, then a doubt and a cut by kDirectCut x the cost (LatHold's settings)
        h.Frames(380, Reading(Direct::Counted, 10.0, 1.0));
        const int early = h.Count("may cost") + h.Count("costs frame time"), settling = h.Count("no verdict yet, the pacer settles");
        h.Frames(180, Reading(Direct::Counted, 10.0, 1.0));
        Ok(early == 0 && settling >= 5 && h.Count("may cost frame time (direct)") == 1 && h.Count("costs frame time (direct)") == 1 && std::abs(h.c.shortMs - 2.5) < 1e-9 &&
           h.offs == 0,
           "a wait that costs 1 ms a frame: %d verdicts in the first 9.5 s (%d windows settling), then %d doubts, %d cuts, cut %.2f ms (2.5 expected)", early, settling,
           h.Count("may cost frame time (direct)"), h.Count("costs frame time (direct)"), h.c.shortMs);
    }
    {
        HandCheck h;   // ... with AutoPace.h's settings: 2 ms, then 1 ms (3 ms in all), then off for kOffS
        h.c.cutCost = AutoPace::kCutCost; h.c.cutMaxMs = AutoPace::kCutMaxMs; h.c.cutSumMs = AutoPace::kCutSumMs;
        h.Frames(1000, Reading(Direct::Counted, 10.0, 1.0));
        Ok(h.Count("shorter from here on") == 2 && h.Count("no wait for 15 s") == 1 && h.c.state == lowlat::Check::Off && h.offs > 0,
           "a wait that costs whatever it is cut by: %d cuts, %d times off, state %d", h.Count("shorter from here on"), h.Count("no wait for 15 s"), h.c.state);
    }
    {
        HandCheck h;   // one frame in 70 idles 20 ms (one a window at most): the frame that idled most is left out, no doubt
        h.Frames(1200, Reading(Direct::Counted, 10.0, 0.0), 70, 20.0);
        Ok(h.Count("may cost") == 0 && h.c.shortMs == 0, "one odd frame a window: %d doubts", h.Count("may cost"));
        HandCheck k;   // two odd frames in one window: 20 ms in one of some 60 frames is 0.34 ms a frame, within its noise
        k.Frames(500, Reading(Direct::Counted, 10.0, 0.0));
        k.Frames(60, Reading(Direct::Counted, 10.0, 0.0), 30, 20.0);
        k.Frames(600, Reading(Direct::Counted, 10.0, 0.0));
        Ok(k.Count("may cost frame time (direct)") == 0 && k.Count("costs frame time") == 0 && k.c.shortMs == 0, "two odd frames in one window: %d doubts, %d cuts",
           k.Count("may cost frame time (direct)"), k.Count("costs frame time"));
        HandCheck m;   // every frame of one window idles 1 ms, then none: a doubt that the next window does not confirm
        m.Frames(500, Reading(Direct::Counted, 10.0, 0.0));
        m.OneWindow(Reading(Direct::Counted, 10.0, 0.0));
        m.OneWindow(Reading(Direct::Counted, 10.0, 1.0));
        m.Frames(600, Reading(Direct::Counted, 10.0, 0.0));
        Ok(m.Count("may cost frame time (direct)") == 1 && m.Count("costs frame time") == 0 && m.c.shortMs == 0, "one window that costs 1 ms a frame: %d doubts, %d cuts",
           m.Count("may cost frame time (direct)"), m.Count("costs frame time"));
    }
    {
        HandCheck h;   // frames left out: no verdict, nothing changes; the line says why
        h.Frames(400, Reading(Direct::Cap, 10.0, 0.0));
        h.Frames(400, Reading(Direct::Cpu, 10.0, 0.0));
        h.Frames(400, Reading(Direct::Paced, 10.0, 0.0));
        h.Frames(400, Reading(Direct::NoWait, 0.0, 0.0));
        const std::vector<WinLine> v = WinLines(h.log);
        const WinLine s = Sum(v, 0, 1e9);   // (the first readings settle, and the last window is not closed yet)
        Ok(h.Count("is kept") + h.Count("may") + h.Count("costs") + h.Count("no wait for") == 0 && h.c.shortMs == 0 && h.offs == 0 && s.cap >= 350 && s.cpu == 400 &&
           s.paced == 400 && s.noWait >= 150 && s.counted == 0,
           "frames left out: %d verdicts, %d cap, %d cpu, %d paced, %d no wait in the lines", h.Count("is kept") + h.Count("may") + h.Count("costs"), s.cap, s.cpu, s.paced,
           s.noWait);
    }
    {
        // the display paces: in two frames of three the GPU waited for the work and the Present stood, the third came a
        // little late for the display and its GPU waited 2 ms: no verdict. With only one frame in four standing, the
        // GPU's idle is the wait's: cut
        HandCheck h, k;
        for (int i = 0; i < 400; ++i)
        {
            Direct s = Reading(Direct::Paced, 10.0, 0.0);
            s.stood = true;
            h.Frames(2, s);
            h.Frames(1, Reading(Direct::Counted, 10.0, 2.0));
            k.Frames(1, s);
            k.Frames(3, Reading(Direct::Counted, 10.0, 2.0));
        }
        Ok(h.Count("may cost") + h.Count("costs frame time") == 0 && h.Count("no verdict, the display paces the frames") >= 10 && h.c.shortMs == 0,
           "the display paces: %d doubts and cuts, %d windows without a verdict", h.Count("may cost") + h.Count("costs frame time"),
           h.Count("no verdict, the display paces the frames"));
        Ok(k.Count("costs frame time (direct)") >= 1, "one frame in four stood: %d cuts", k.Count("costs frame time (direct)"));
    }
    {
        HandCheck h;   // a cut grows back while the frames' work stands kLongerMs + kRoomMs in the queue at the least
        h.c.shortMs = 2.0;
        h.Frames(1800, Reading(Direct::Counted, 10.0, 0.0, -1, 3.0));
        HandCheck k;   // ... and not with less room
        k.c.shortMs = 2.0;
        k.Frames(1800, Reading(Direct::Counted, 10.0, 0.0, -1, 2.0));
        Ok(h.c.shortMs == 0 && h.Count("longer again") == 4 && k.c.shortMs == 2.0 && k.Count("longer again") == 0,
           "room for a longer wait: the cut from 2 ms to %.2f in 45 s (%d steps); with 2 ms of room it stays %.2f", h.c.shortMs, h.Count("longer again"), k.c.shortMs);
    }
    {
        HandCheck h;   // sampled frames: no verdict without kDirectMid of them; a cost between the submissions counts
        h.c.directMid = true;
        h.Frames(400, Reading(Direct::Counted, 10.0, 0.0));
        const int none = h.Count("may cost") + h.Count("is kept");
        h.Frames(600, Reading(Direct::Counted, 10.0, 0.0, 1.0));
        Ok(none == 0 && h.Count("costs frame time (direct)") >= 1 && h.Count("it is 2.5 ms shorter from here on") == 1,
           "a cost between the submissions of sampled frames: %d verdicts without sampled frames, %d cuts, the first by 2.5 ms: %d", none,
           h.Count("costs frame time (direct)"), h.Count("it is 2.5 ms shorter from here on"));
    }
    {
        HandCheck h;   // no reading for kDirectStaleS: the check that takes the wait away, until readings come again
        h.Frames(400, Reading(Direct::Counted, 10.0, 0.0));
        h.Frames(1800, Reading(Direct::Counted, 10.0, 0.0), 0, 0, false);
        const int fell = h.Count("no direct reading of the wait for 10 s"), ab = h.Count("is kept: frame");
        h.Frames(400, Reading(Direct::Counted, 10.0, 0.0));
        Ok(fell == 1 && ab >= 1 && h.offs >= lowlat::Check::kFrames && h.Count("checked by its direct reading from here on") == 2,
           "readings that stop: %d fallbacks, %d verdicts of the other check, %d frames without the wait, %d times back to the direct reading", fell, ab, h.offs,
           h.Count("checked by its direct reading from here on"));
    }
}

// 8c. The direct reading of the simulated game, frame by frame, as AutoPace.h feeds the check
// 4x; IGDEXT_XELL_GPU=<gpu> (2: measured only); a margin (negative: every frame that much later); late = false:
// IGDEXT_XELL_LATE=0 (a wait made too long by a margin is then too long by the margin alone: with the time inside
// Present on, every cut lets the Presents stand again and that term takes it back)
static NewPace Pacer(int gpu, double margin, bool late = true)
{
    NewPace p;
    p.p.genFrames = 3; p.p.gpu = gpu; p.p.marginMs = margin; p.p.late = late;
    return p;
}
static void XellCap40(Game& g) { g.xellCap = 40; g.display = 40; }   // XeSS-FG paces the images at the capped rate
static void OwnCap40(Game& g) { g.ownCap = 40; g.display = 40; }
static void NoCap(Game& g) { g.ownCap = 0; g.xellCap = 0; g.display = 0; }
static Game OnePiece(uint64_t seed)   // the game's work in one submission
{
    Game g = GpuQueue(seed);
    g.listShare[0] = 1; g.listShare[1] = g.listShare[2] = 0;
    return g;
}

// (1) GPU-bound, a wait that is too long: the game's work comes in one piece, 10.7 ms before the GPU gets free (the
// lower tenth); every frame starts 8 ms later than the wait says (a margin): the frames come late for the render
// thread, XeSS-FG lets their Presents return later with the GPU, and the GPU waits about 1.4 ms before each frame
static void DirectTooLong()
{
    NewPace none = Pacer(2, 1000), too = Pacer(2, -8, false), ab = Pacer(2, -8, false);
    none.p.chk.on = false;
    ab.p.chk.direct = 0;
    const Run z = Play(OnePiece(81), none, 18000), r = Play(OnePiece(81), too, 18000), a = Play(OnePiece(81), ab, 18000);
    const std::vector<WinLine> v = WinLines(r.log);
    const int first = r.Find("costs frame time (direct)");
    const WinLine b = Sum(v, 0, first >= 0 ? r.f[first].t : 1e9);
    Show("(1) no wait", z, 12000, 18000);
    Show("(1) too long, direct", r, 12000, 18000);
    Show("(1) too long, the check that takes it away", a, 12000, 18000);
    ShowWin("(1) windows before the first cut", b);
    Lines(r, "(direct)", 4);
    Ok(first > 0 && r.f[first].t - T0(r) < 40, "(1) the first cut comes %.0f s after the start", first > 0 ? r.f[first].t - T0(r) : -1.0);
    Ok(b.counted > b.frames * 0.8 && b.cost > 1.0 && b.cost < 3.0 && b.inside < 0.1, "(1) before the cut: %d of %d frames counted, the GPU idles %.2f ms a frame for the wait (%.2f inside)",
       b.counted, b.frames, b.cost, b.inside);
    Ok(r.f.back().cut >= 1.5 && r.f.back().cut <= AutoPace::kCutSumMs + 1e-9 && r.Count("no wait for") == 0, "(1) cut %.2f ms at the end, %d times off", r.f.back().cut,
       r.Count("no wait for"));
    Ok(r.Mean(12000, 18000, &Frame::gpuInterval) < z.Mean(12000, 18000, &Frame::gpuInterval) * (1 + lowlat::Check::kCost),
       "(1) the GPU finishes a frame every %.3f ms at the end, %.3f without a wait (within the check's limit)", r.Mean(12000, 18000, &Frame::gpuInterval),
       z.Mean(12000, 18000, &Frame::gpuInterval));
    printf("    the check that takes the wait away: first cut at %.0f s, cut %.2f ms at the end\n", a.Find("shorter from here on") >= 0 ? a.f[a.Find("shorter from here on")].t - T0(a) : -1.0,
           a.f.back().cut);
}

// (2) GPU-bound, a wait that is right: the work stands in the queue, no idle: kept, the gain is the wait
static void DirectRight()
{
    NewPace none = Pacer(0, 1000), rule = Pacer(1, 0), reps = Pacer(2, 0);
    none.p.chk.on = false;
    const Run z = Play(GpuQueue(82), none, 18000), r = Play(GpuQueue(82), rule, 18000), s = Play(GpuQueue(82), reps, 18000);
    const WinLine wr = Sum(WinLines(r.log), 0, 1e9), ws = Sum(WinLines(s.log), 0, 1e9);
    Show("(2) no wait", z, 12000, 18000);
    Show("(2) the GPU's side's start, direct", r, 12000, 18000);
    Show("(2) the reports' wait, direct", s, 12000, 18000);
    ShowWin("(2) the GPU's side's start", wr);
    ShowWin("(2) the reports' wait", ws);
    for (const Run* x : { &r, &s })
        Ok(x->Count("may cost") == 0 && x->Count("costs frame time") == 0 && x->Count("no wait for") == 0 && x->Count("is kept (direct)") == 1 && x->f.back().cut == 0,
           "(2) %d doubts, %d cuts, %d times off, kept %d times in the log", x->Count("may cost"), x->Count("costs frame time"), x->Count("no wait for"),
           x->Count("is kept (direct)"));
    Ok(wr.counted > wr.frames * 0.95 && ws.counted > ws.frames * 0.95 && wr.gain > wr.wait * 0.97 && ws.gain > ws.wait * 0.97,
       "(2) %d of %d and %d of %d frames counted; gain %.2f of a wait of %.2f ms, %.2f of %.2f", wr.counted, wr.frames, ws.counted, ws.frames, wr.gain, wr.wait, ws.gain,
       ws.wait);
    Ok(r.Mean(12000, 18000, &Frame::gpuInterval) < z.Mean(12000, 18000, &Frame::gpuInterval) * 1.003 &&
       s.Mean(12000, 18000, &Frame::gpuInterval) < z.Mean(12000, 18000, &Frame::gpuInterval) * 1.003,
       "(2) the GPU finishes a frame every %.3f / %.3f ms, %.3f without a wait", r.Mean(12000, 18000, &Frame::gpuInterval), s.Mean(12000, 18000, &Frame::gpuInterval),
       z.Mean(12000, 18000, &Frame::gpuInterval));
}

// (3) a cutscene held at 25 fps (40 ms a frame for a GPU that needs 31), 75 s in the middle of play: by XeLL's
// interval (the game's minimumIntervalUs), and by the game's own frame limit; XeSS-FG paces the images at that
// rate, so the frames' Presents stand and the time inside Present gives them a wait (the reports' wait itself is
// none there: the frames come late by the cap). The pacer as it is by default on this path (the GPU's side's start)
static void DirectCutscene()
{
    for (int how = 0; how < 2; ++how)
    {
        const char* name = how ? "(3) the game's own limit" : "(3) XeLL's interval";
        const std::vector<Change> cut = { { 6000, how ? OwnCap40 : XellCap40 }, { 7900, NoCap } };
        NewPace d = Pacer(1, 0), o = Pacer(1, 0);
        o.p.chk.direct = 0;
        const Run r = Play(GpuQueue(83 + how), d, 14000, cut), a = Play(GpuQueue(83 + how), o, 14000, cut);
        const std::vector<WinLine> v = WinLines(r.log);
        const double s0 = r.f[6000].t + 3, s1 = r.f[7900].t;
        const WinLine in3 = Sum(v, s0, s1), after = Sum(v, r.f[8600].t, 1e9);
        printf("  %s, %.0f s:\n", name, s1 - r.f[6000].t);
        ShowWin("in the cutscene", in3);
        ShowWin("after it", after);
        Show("  frames in the cutscene", r, 6100, 7900);
        Show("  frames after the cutscene", r, 8600, 14000);
        Show("  ... the check that takes the wait away", a, 8600, 14000);
        // (from frame 3000 on: the start, where the pacer's own terms settle, is the business of the tests above)
        const double t3 = r.f[3000].t;
        Ok(CountFrom(r, "may cost", t3) + CountFrom(r, "costs frame time", t3) + CountFrom(r, "no wait for", t3) + CountFrom(r, "not lower", t3) == 0 &&
           r.f.back().cut == r.f[5999].cut,
           "%s: %d doubts, %d cuts, %d times off with the direct reading; cut %.2f ms before the cutscene and %.2f at the end", name, CountFrom(r, "may cost", t3),
           CountFrom(r, "costs frame time", t3), CountFrom(r, "no wait for", t3), r.f[5999].cut, r.f.back().cut);
        // the cutscene's frames: capped (XeLL's interval), or paced by the release their Present waited for (the game's
        // own limit, where XeSS-FG's image pacing holds the Present: no window there gives a verdict)
        int noVerdict = 0, wins = 0;
        for (const WinLine& w : v)
            if (w.t >= s0 && w.t < s1) { ++wins; noVerdict += w.what.find("no verdict") != std::string::npos; }
        Ok(r.Mean(6100, 7900, &Frame::wait) > 1.0 && wins > 0 && noVerdict == wins && (how ? in3.paced : in3.cap) * 10 > in3.frames * 7,
           "%s: a wait of %.2f ms in the cutscene; %d of %d windows without a verdict; %d of %d frames counted (%d cap, %d cpu, %d paced, %d no wait)", name,
           r.Mean(6100, 7900, &Frame::wait), noVerdict, wins, in3.counted, in3.frames, in3.cap, in3.cpu, in3.paced, in3.noWait);
        Ok(after.counted > after.frames * 0.9, "%s: after it %d of %d frames counted again", name, after.counted, after.frames);
        printf("    the check that takes the wait away, in the cutscene and after it:\n");
        int k = 0;
        for (const std::string& l : a.log)
            if (atof(l.c_str()) >= r.f[6000].t && (strstr(l.c_str(), "kept") || strstr(l.c_str(), "lower") || strstr(l.c_str(), "cost") || strstr(l.c_str(), "put off")) && k++ < 6)
                printf("      %s\n", l.c_str());
    }
}

// (4) CPU-bound: the game thread needs 36 ms a frame and the GPU 31: the wait is none, and a wait made on purpose
// (every frame 8 ms later) comes on top of a frame that is late for the render thread anyway: left out (cpu)
static void DirectCpu()
{
    auto cpu = [](uint64_t seed) { Game g = GpuQueue(seed); g.cpu = 36; g.jitter = 1.0; return g; };
    NewPace d0 = Pacer(2, 0), d3 = Pacer(2, -8), o3 = Pacer(2, -8);
    o3.p.chk.direct = 0;
    const Run r0 = Play(cpu(86), d0, 12000), r3 = Play(cpu(86), d3, 12000), a3 = Play(cpu(86), o3, 12000);
    const WinLine w0 = Sum(WinLines(r0.log), 0, 1e9), w3 = Sum(WinLines(r3.log), 0, 1e9);
    Show("(4) CPU-bound", r0, 6000, 12000);
    Show("(4) CPU-bound, 8 ms later", r3, 6000, 12000);
    ShowWin("(4) CPU-bound", w0);
    ShowWin("(4) CPU-bound, 8 ms later", w3);
    Ok(r0.Count("costs frame time") + r0.Count("no wait for") + r3.Count("costs frame time") + r3.Count("no wait for") == 0 && r3.f.back().cut == 0,
       "(4) CPU-bound: %d cuts and %d times off", r0.Count("costs frame time") + r3.Count("costs frame time"), r0.Count("no wait for") + r3.Count("no wait for"));
    Ok(w3.counted * 10 < w3.frames && (w3.cpu + w3.noWait) * 10 > w3.frames * 8, "(4) 8 ms later: %d of %d frames counted, %d cpu, %d no wait", w3.counted,
       w3.frames, w3.cpu, w3.noWait);
    printf("    the check that takes the wait away, 8 ms later: %d cuts, %d times off, cut %.2f ms at the end, frame %.3f ms (%.3f with the direct reading)\n",
           a3.Count("shorter from here on"), a3.Count("no wait for"), a3.f.back().cut, a3.Mean(6000, 12000, &Frame::interval), r3.Mean(6000, 12000, &Frame::interval));
}

// (5) the display paces the frames (FIFO, a frame limiter): a Present returns 36 ms after the one before at the
// soonest, the GPU needs 31: XeSS-FG's later images wait for the display, and the GPU idles 5 ms a frame
static void DirectDisplay()
{
    auto fifo = [](uint64_t seed) { Game g = GpuQueue(seed); g.display = 36; return g; };
    NewPace d = Pacer(1, 0), e = Pacer(2, 0);
    const Run r = Play(fifo(87), d, 12000), s = Play(fifo(87), e, 12000);
    const WinLine wr = Sum(WinLines(r.log), 0, 1e9), ws = Sum(WinLines(s.log), 0, 1e9);
    Show("(5) the display paces, GPU's side's start", r, 6000, 12000);
    Show("(5) the display paces, the reports' wait", s, 6000, 12000);
    ShowWin("(5) the GPU's side's start", wr);
    ShowWin("(5) the reports' wait", ws);
    Ok(r.Count("costs frame time") + r.Count("no wait for") + s.Count("costs frame time") + s.Count("no wait for") == 0 && r.f.back().cut == 0 && s.f.back().cut == 0,
       "(5) the display: %d cuts, %d times off", r.Count("costs frame time") + s.Count("costs frame time"), r.Count("no wait for") + s.Count("no wait for"));
    // the windows after the start: no verdict, the display paces (the frames in them that came a little late for
    // the display show 2 - 3 ms of GPU idle each: the display's slack)
    int all = 0, paced = 0;
    for (const WinLine& w : WinLines(r.log))
        if (w.t >= r.f[3000].t) { ++all; paced += w.what.find("the display paces") != std::string::npos; }
    Ok(all > 0 && paced * 10 >= all * 8, "(5) %d of %d windows after the start say that the display paces the frames (the counted frames' idle %.2f ms a frame)",
       paced, all, wr.cost);
}

// (6) Wuthering Waves' kind of frame: the light first piece (3 ms of the GPU's 23) comes before the GPU is free,
// the second 7 ms after it (every frame 7 ms later than the wait says): the GPU waits about 1 ms a frame in the
// middle of the frames, which only the sampled frames show
static void DirectMiddle()
{
    NewPace d = Pacer(2, -7, false);
    const Run r = Play(GpuQueue(88), d, 18000);
    const std::vector<WinLine> v = WinLines(r.log);
    const int first = r.Find("costs frame time (direct)");
    const WinLine b = Sum(v, 0, first >= 0 ? r.f[first].t : 1e9);
    Show("(6) the middle of the frame", r, 12000, 18000);
    ShowWin("(6) windows before the first cut", b);
    Lines(r, "(direct)", 4);
    Ok(first > 0 && b.inside > 0.5 && b.inside > 5 * b.before, "(6) before the cut the GPU idles %.2f ms a frame in the middle of the frames and %.2f before them (cut at %d)",
       b.inside, b.before, first);
    Ok(r.f.back().cut >= 1.5 && r.Count("no wait for") == 0, "(6) cut %.2f ms at the end, %d times off", r.f.back().cut, r.Count("no wait for"));
}

// (7) the scene changes during a window: the GPU's work 23 -> 27 ms a frame at frame 6000, -> 19 at 12000, with the
// GPU's side's start. And a wait that is right until the render thread hands the frame's second piece over 7 ms
// later (frame 9000; every frame 5 ms later than the reports' wait says, the second piece 2 ms in the queue before
// that): from there it leaves the GPU idle between the pieces, and only from there is it cut
static void DirectScenes()
{
    const std::vector<Change> scenes = { { 6000, [](Game& g) { g.gpu = 27; } }, { 12000, [](Game& g) { g.gpu = 19; } } };
    NewPace d = Pacer(1, 0);
    const Run r = Play(GpuQueue(89), d, 18000, scenes);
    Show("(7) heavier, then lighter", r, 0, 18000);
    const double t3 = r.f[3000].t;
    Ok(CountFrom(r, "may cost", t3) + CountFrom(r, "costs frame time", t3) + CountFrom(r, "no wait for", t3) == 0 && r.f.back().cut == r.f[3000].cut,
       "(7) scenes that change: %d doubts, %d cuts, %d times off (after the start); cut %.2f ms then, %.2f at the end", CountFrom(r, "may cost", t3),
       CountFrom(r, "costs frame time", t3), CountFrom(r, "no wait for", t3), r.f[3000].cut, r.f.back().cut);
    const std::vector<Change> later = { { 9000, [](Game& g) { g.listAt[1] = 14; } } };
    NewPace e = Pacer(2, -5, false);
    const Run s = Play(GpuQueue(90), e, 18000, later);
    const double s3 = s.f[3000].t, s9 = s.f[9000].t;
    const int before = CountFrom(s, "costs frame time (direct)", s3) - CountFrom(s, "costs frame time (direct)", s9);
    int first = -1;
    for (size_t i = 0; i < s.log.size() && first < 0; ++i)
        if (atof(s.log[i].c_str()) >= s9 && strstr(s.log[i].c_str(), "costs frame time (direct)")) first = s.At(s.log[i]);
    Show("(7) the second piece later, before", s, 3000, 9000);
    Show("(7) ... after", s, 12000, 18000);
    Ok(before == 0 && first > 9000 && s.f[first].t - s9 < 15, "(7) %d cuts between frame 3000 and the change, the first after it %.1f s later (frame %d)", before,
       first > 0 ? s.f[first].t - s9 : -1.0, first);
}

static void DirectGames()
{
    printf("the direct reading of a simulated game\n");
    DirectTooLong();
    DirectRight();
    DirectCutscene();
    DirectCpu();
    DirectDisplay();
    DirectMiddle();
    DirectScenes();
}

// 8d. =ab: the check that takes the wait away, with the direct reading next to it, waits as with that check alone; and
// where the stamps stop, the direct reading hands over to that check and takes over again when they come back
struct StampsGone : NewPace
{
    int calls = 0, from = 0, to = 0;
    void GpuFrames(const GpuStamps* f, int n) { ++calls; p.GpuFrames(f, calls >= from && calls < to ? 0 : n); }
};
static void DirectAb()
{
    printf("the direct reading: =ab, and a reading that stops\n");
    NewPace ab = Pacer(1, 0), old = Pacer(1, 0);
    ab.p.chk.direct = 2; old.p.chk.direct = 0;
    const Run a = Play(GpuQueue(91), ab, 18000), o = Play(GpuQueue(91), old, 18000);
    Lines(a, "next to this verdict", 2);
    Ok(a.hash == o.hash, "=ab waits %s the check alone", a.hash == o.hash ? "as" : "otherwise than");
    Ok(a.Count("direct (ab), 1.5 s") >= 50 && a.Count("direct (ab) next to this verdict") >= 1 && a.Count("is kept: frame") >= 1,
       "=ab: %d window lines, %d next to a verdict of the other check (%d kept)", a.Count("direct (ab), 1.5 s"), a.Count("direct (ab) next to this verdict"),
       a.Count("is kept: frame"));
    StampsGone g;
    g.p.genFrames = 3; g.p.gpu = 1; g.from = 6000; g.to = 12000;
    const Run r = Play(GpuQueue(92), g, 18000);
    const int fell = r.Find("no direct reading of the wait"), back = r.Find("checked by its direct reading from here on", 2);
    Lines(r, "direct reading", 3);
    Ok(fell > 6000 && r.f[fell].t - r.f[6000].t < lowlat::Check::kDirectStaleS + 1 && r.Count("is kept: frame") >= 1 && back >= 12000,
       "stamps from frame 6000 to 12000 not there: the other check from frame %d (%d verdicts), the direct reading again from frame %d", fell, r.Count("is kept: frame"), back);
}

// ---------------------------------------------------------------------------------------------------------------
// 9. What the deck runs of the direct reading showed (ph13, ph14, 2026-12-18), and what was changed for it

// (1) Frames whose time varies as Wuthering Waves 4x's do on the deck (31.6 ms, 1.9 ms from one frame to the next: the
// medians of 281 windows of steady play): the halves of a window differ by more than 2 x the limit in about a quarter
// of the windows by chance alone, and "the frame time is changing" took that many verdicts away. With the standard
// errors as well, a few; a frame time that does change still gives no verdict across the change
static void DeckSteady()
{
    printf("the deck: frame times that vary, and one that changes\n");
    using lowlat::Direct;
    HandCheck h;
    h.frameMs = 31.6; h.frameSd = 1.9;
    h.Frames(3000, Reading(Direct::Counted, 18.0, 0.0));   // about 95 s
    const double step = h.t;
    h.frameMs = 36.0;
    h.Frames(600, Reading(Direct::Counted, 18.0, 0.0));
    int all = 0, changing = 0, band = 0, after = 0, acrossChanging = 0;
    std::string across;   // the window the step is in and the one after it
    for (const WinLine& w : WinLines(h.log))
    {
        if (w.what.find("settles") != std::string::npos) continue;
        const bool ch = w.what.find("changing") != std::string::npos;
        if (w.t < step)
        {
            const double limit = std::max(lowlat::Check::kCostMs, lowlat::Check::kCost * w.frame);
            ++all; changing += ch;
            band += std::abs(w.halves) > lowlat::Check::kSteady * limit || std::abs(w.prev) > lowlat::Check::kSteady * limit;
        }
        else if (after++ < 2) { across += (across.empty() ? "" : " / ") + w.what; acrossChanging += ch; }
    }
    printf("    %d windows of steady frames: %d 'the frame time is changing', %d over 2 x the limit alone; the windows of a step to 36 ms: %s\n",
           all, changing, band, across.c_str());
    Ok(all >= 50 && changing * 20 <= all && band * 5 >= all, "frames 31.6 ms +- 1.9: %d of %d windows 'changing' (%d beyond 2 x the limit alone)", changing, all, band);
    Ok(acrossChanging >= 1, "a step from 31.6 to 36 ms: the window it is in and the next say '%s'", across.c_str());
}

// (2) CONTROL Resonant 4x on an FSR route: the hold made the GPU idle 0.20 ms a frame, 0.12 ms apart from window to window,
// 0.6 % of a 33 ms frame; 7 of 65 windows of play went over the limit of 1 %. Here a share of the frames idles a while
// and the others not, as LatHold's readings are (its settings: the members as made, abCost), for 30 minutes: no cut.
// A real cost of 1.5 % or 2 % with the same spread is still cut
static void DeckNoisyCost()
{
    printf("the deck: a cost a little under the limit, with its noise\n");
    using lowlat::Direct;
    struct { double share, idleMs, minutes; const char* name; } t[] = {
        { 0.17, 1.6, 30, "0.6 %" }, { 0.30, 2.0, 5, "1.5 %" }, { 0.34, 2.3, 5, "2 %" } };
    double firstCut[3] = { -1, -1, -1 };
    for (int i = 0; i < 3; ++i)
    {
        HandCheck h;
        h.c.abCost = lowlat::Check::kAbCost;
        h.frameMs = 33.0; h.frameSd = 0.8;
        h.idleShare = t[i].share; h.idleMs = t[i].idleMs;
        h.allLines = true;
        const double t0 = h.t;
        h.Frames((int) (t[i].minutes * 60000 / 33.0), Reading(Direct::Counted, 15.7, 0.0));
        double sum = 0, sq = 0, noise = 0; int n = 0, over = 0, pairs = 0, noisy = 0; bool was = false;
        for (const WinLine& w : WinLines(h.log))
        {
            if (w.counted < lowlat::Check::kDirectMin || w.what.find("settles") != std::string::npos) { was = false; continue; }
            const double limit = std::max(lowlat::Check::kCostMs, lowlat::Check::kCost * w.frame);
            sum += w.cost; sq += w.cost * w.cost; noise += w.noise; ++n;
            const bool o = w.cost > limit;
            over += o; pairs += o && was; was = o;
            noisy += w.cost > limit + lowlat::Check::kCostNoise * w.noise;
        }
        const double mean = n ? sum / n : 0, sd = n > 1 ? std::sqrt(std::max(0.0, (sq - n * mean * mean) / (n - 1))) : 0;
        for (const std::string& l : h.log)
            if (firstCut[i] < 0 && strstr(l.c_str(), "costs frame time (direct)")) firstCut[i] = atof(l.c_str()) - t0;
        printf("    %-5s %3d windows: idle %.2f ms a frame (%.2f %%), %.2f apart (noise in the lines %.2f); %d over the limit (%d in a row), %d over it by 2 x the noise; "
               "in %.0f minutes %d doubts, %d cuts (the first %.0f s in)\n", t[i].name, n, mean, 100 * mean / 33.0, sd, n ? noise / n : 0.0, over, pairs, noisy,
               t[i].minutes, h.Count("may cost frame time (direct)"), h.Count("costs frame time (direct)"), firstCut[i]);
        if (i == 0)
            Ok(n > 1000 && mean > 0.15 && mean < 0.25 && sd > 0.08 && sd < 0.16 && over >= 50 && pairs >= 3 && h.Count("costs frame time (direct)") == 0 &&
               h.c.shortMs == 0,
               "a cost of %.2f ms a frame (%.2f apart), %d of %d windows over the limit (%d in a row, each pair a cut without the noise): %d cuts in 30 minutes", mean,
               sd, over, n, pairs, h.Count("costs frame time (direct)"));
    }
    Ok(firstCut[1] > 0 && firstCut[1] < 300 && firstCut[2] > 0 && firstCut[2] < 120, "a real cost is cut: 1.5 %% after %.0f s, 2 %% after %.0f s", firstCut[1], firstCut[2]);
}

// (3) Where no reading comes, the check that takes the wait away reads Wuthering Waves 4x's wait, which costs no frame
// time, as +0.94 % with a spread of 1.09 % (215 readings, 71 launches): as frames 1 % longer with the wait in them,
// one frame 1 ms off from the next. Two hours: at 1 % (as made) the wait is cut, at kAbCost not. A wait that does cost
// 3 % is cut at kAbCost as well
static void DeckFallback()
{
    printf("the deck: the check that takes the wait away, where no reading comes\n");
    using lowlat::Direct;
    int cuts[2] = { 0, 0 };
    for (int i = 0; i < 2; ++i)
    {
        HandCheck h;
        h.c.abCost = i ? lowlat::Check::kAbCost : lowlat::Check::kCost;
        h.frameMs = 25.0; h.frameSd = 1.0; h.waitCostMs = 0.25;
        h.Frames(288000, Reading(Direct::Counted, 10.0, 0.0), 0, 0, false);
        cuts[i] = h.Count("shorter from here on") + h.Count("no wait for");
        printf("    limit %.0f %%: %d verdicts kept, %d doubts, %d cuts or times off\n", 100 * h.c.abCost, h.Count("is kept: frame"), h.Count("may cost frame time"), cuts[i]);
    }
    Ok(cuts[0] >= 1 && cuts[1] == 0, "a wait that the check reads as 1 %% (two hours): %d cuts at 1 %%, %d at %.0f %%", cuts[0], cuts[1], 100 * lowlat::Check::kAbCost);
    HandCheck c;
    c.c.abCost = lowlat::Check::kAbCost;
    c.frameMs = 25.0; c.frameSd = 1.0; c.waitCostMs = 0.75;
    c.Frames(4800, Reading(Direct::Counted, 10.0, 0.0), 0, 0, false);   // 2 minutes
    Ok(c.Count("costs frame time") >= 1, "a wait that costs 3 %%: %d cuts in 2 minutes at %.0f %%", c.Count("costs frame time"), 100 * lowlat::Check::kAbCost);
}

// (5) A frame limit begins (SteamOS's limit at 40 on CONTROL Resonant 4x, an FSR route, 2026-12-19): the frames go from
// 32 to 47, 50 and 83 ms while LatHold follows with its hold, from 15 to 26, 29 and 59 ms, and the GPU idles 4.9 and
// 3.5 ms a frame before the work while the limit holds the display; the reading took that for the hold's cost and cut
// it by 8.8 ms. With the wait moving there is no verdict: no doubt and no cut, before, during or after the limit
static void DeckLimitOnset()
{
    printf("the deck: a frame limit begins, and the wait follows it\n");
    using lowlat::Direct;
    HandCheck h;
    h.c.abCost = lowlat::Check::kAbCost;
    h.frameSd = 0.8;
    h.idleShare = 0.17; h.idleMs = 1.2;
    h.allLines = true;
    // stretches: seconds, frame time from -> to, wait from -> to, the GPU's idle a frame (a share of the frames: 0.9)
    struct { double s, f0, f1, w0, w1, idle; } st[] = {
        { 60, 32, 32, 15, 15, 0 },      // play
        { 0.5, 32, 47, 15, 18, 4.9 },   // the limit begins: the frames are at 47 ms at once, the hold follows
        { 2.5, 47, 47, 18, 26, 4.9 },
        { 2.5, 47, 47, 26, 29, 3.5 },
        { 10, 47, 83, 29, 59, 1.0 },
        { 25, 83, 64, 59, 36, 0.5 },    // the limit holds
        { 6, 64, 32, 36, 15, 0.1 },     // it ends
        { 60, 32, 32, 15, 15, 0 } };    // play
    int doubtsIn = 0;
    for (const auto& x : st)
    {
        if (x.idle > 0) { h.idleShare = 0.9; h.idleMs = x.idle / 0.9; } else { h.idleShare = 0.17; h.idleMs = 1.2; }
        const int before = h.Count("may cost frame time (direct)");
        for (double done = 0; done < x.s * 1000;)
        {
            const double k = done / (x.s * 1000);
            h.frameMs = x.f0 + (x.f1 - x.f0) * k;
            h.frameSd = 0.025 * h.frameMs;
            h.Frames(1, Reading(Direct::Counted, x.w0 + (x.w1 - x.w0) * k, 0.0));
            done += h.frameMs;
        }
        if (x.idle > 0) doubtsIn += h.Count("may cost frame time (direct)") - before;
    }
    const int moving = h.Count("no verdict, the wait is moving");
    printf("    %d windows 'the wait is moving', %d doubts (%d while the limit began or held), %d cuts, cut %.1f ms, %d verdicts kept\n", moving,
           h.Count("may cost frame time (direct)"), doubtsIn, h.Count("costs frame time (direct)"), h.c.shortMs, h.Count("is kept (direct)"));
    Ok(h.Count("costs frame time (direct)") == 0 && h.c.shortMs == 0 && doubtsIn == 0 && moving >= 3,
       "a frame limit begins: %d cuts (cut %.1f ms), %d doubts while it began or held, %d windows with the wait moving", h.Count("costs frame time (direct)"),
       h.c.shortMs, doubtsIn, moving);
}

// (6) The same limit on an FSR route once LatHold's hold has followed it (CONTROL Resonant 4x, 2026-12-20): for 20 s the
// hold stays at 24 - 26 ms, the frames at 46 - 47 ms, the GPU idles 2 - 3.7 ms a frame before the work, and 2 - 6 of
// the 26 - 42 frames of a window stand in front of their Present while the GPU waits; the reading cut the hold by
// 9 ms. With LatHold's displayStood those windows give no verdict; without it the hold is cut
static void DeckLimitStood()
{
    printf("the deck: a frame limit that holds, on an FSR route\n");
    using lowlat::Direct;
    int cuts[2] = { 0, 0 }, display[2] = { 0, 0 };
    for (int k = 0; k < 2; ++k)
    {
        HandCheck h;
        h.c.abCost = lowlat::Check::kAbCost;
        h.c.displayStood = k ? 2 : 0;
        h.allLines = true;
        h.frameMs = 32.0; h.frameSd = 0.8; h.idleShare = 0.17; h.idleMs = 1.2;
        h.Frames((int) (60000 / 32.0), Reading(Direct::Counted, 15.0, 0.0));   // play
        h.frameMs = 47.0; h.frameSd = 1.2; h.idleShare = 0.9; h.idleMs = 3.0 / 0.9;
        lowlat::Direct stood = Reading(Direct::Paced, 25.0, 0.0);
        stood.stood = true;
        for (int i = 0; i < 100; ++i)   // 50 s of the limit, the hold at 25 ms: one frame in eleven stands
        {
            h.Frames(10, Reading(Direct::Counted, 25.0, 0.0));
            h.Frames(1, stood);
        }
        h.frameMs = 32.0; h.frameSd = 0.8; h.idleShare = 0.17; h.idleMs = 1.2;
        h.Frames((int) (60000 / 32.0), Reading(Direct::Counted, 15.0, 0.0));   // play again
        cuts[k] = h.Count("costs frame time (direct)");
        display[k] = h.Count("the display paces the frames");
        printf("    displayStood %d: %d windows paced by the display, %d doubts, %d cuts, cut %.1f ms at the end\n", h.c.displayStood, display[k],
               h.Count("may cost frame time (direct)"), cuts[k], h.c.shortMs);
    }
    Ok(cuts[0] >= 1 && cuts[1] == 0 && display[1] >= 20, "a limit that holds on an FSR route: %d cuts without displayStood, %d with it (%d windows paced by the display)",
       cuts[0], cuts[1], display[1]);
}

// (4) Death Stranding 2 at 4x on the deck: the game thread calls xellSleep about 6 ms into the Present of the frame before,
// which stands 14 ms and more (game thread 5 ms, the GPU 34 + 7 ms a frame, the frame's work submitted at its Present).
// GpuSide.cpp handed over no stamps while a Present was under way, and the direct reading began 115 s after frame
// generation came on (at 3x, where the Present takes 2.5 - 4.9 ms: 4.7 s). Now it hands that Present over unfinished
// and AutoPace.h leaves it out. And readings that come while the check that takes the wait away is in its first window
// (nothing taken away yet) take over at once
static Game Ds2At4x(uint64_t seed)
{
    Game g = GpuQueue(seed);
    g.cpu = 5.0; g.jitter = 0.6; g.render = 0; g.work = 26.2; g.workSpread = 1.0; g.own = 14.0;
    g.gpu = 34.0; g.fgGpu = 7.0; g.submit = 26.0; g.relAfter = 10.3; g.callInPresent = 6.0;
    g.listShare[0] = 1; g.listShare[1] = g.listShare[2] = 0;
    return g;
}
static void DeckStamps()
{
    printf("the deck: the GPU's side while a Present is under way\n");
    // AutoPace::GpuFrames leaves out a Present that is under way, at the end only
    AutoPace a;
    GpuStamps s[40] = {};
    for (int i = 0; i < 40; ++i) s[i].presE = 1000 + i;
    s[4].presE = 0;
    a.GpuFrames(s, 5);
    const bool four = a.gpuN == 4 && a.gpuF[3].presE == 1003;
    a.GpuFrames(s, 4);
    const bool same = a.gpuN == 4 && a.gpuF[3].presE == 1003;
    s[39].presE = 0;
    a.GpuFrames(s, 40);
    Ok(four && same && a.gpuN == AutoPace::kGpuRing && a.gpuF[0].presE == 1007 && a.gpuF[AutoPace::kGpuRing - 1].presE == 1038,
       "the newest Present under way is left out: %s, the frames before it stay (%d of 40, the newest %llu)", four ? "yes" : "no", a.gpuN,
       (unsigned long long) a.gpuF[AutoPace::kGpuRing - 1].presE);
    // the simulated game: when does the direct reading begin?
    double began[2] = { -1, -1 };
    int abVerdicts[2] = { 0, 0 };
    for (int old = 0; old < 2; ++old)
    {
        NewPace p = Pacer(1, 0);
        Game g = Ds2At4x(95);
        g.stampsAsBefore = old;
        const Run r = Play(g, p, 6000);
        const int on = r.Find("frames are held back"), dir = r.Find("checked by its direct reading from here on");
        began[old] = dir >= 0 ? r.f[dir].t - r.f[std::max(on, 0)].t : -1;
        abVerdicts[old] = r.Count("is kept: frame") + r.Count("costs frame time: frame");
        Show(old ? "(stamps as before) Death Stranding 2 at 4x" : "Death Stranding 2 at 4x", r, 3000, 6000);
        if (!old) Lines(r, "is kept (direct)", 1);
    }
    printf("    the direct reading began %.1f s after frame generation came on (%.1f s with the stamps as before: -1 = not in 250 s), the other check gave %d "
           "verdicts first (%d)\n", began[0], began[1], abVerdicts[0], abVerdicts[1]);
    Ok(began[0] > 0 && began[0] < 8 && abVerdicts[0] == 0 && (began[1] < 0 || began[1] > 60) && abVerdicts[1] >= 1,
       "Death Stranding 2 at 4x: the direct reading %.1f s after frame generation came on, with the stamps as before %.1f s", began[0], began[1]);
    // readings that come in B1 of the check that takes the wait away: at once, the wait never taken away
    using lowlat::Direct;
    HandCheck h;
    h.Frames(400, Reading(Direct::Counted, 10.0, 0.0), 0, 0, false);   // 10 s without readings: B1 from 5 s on
    const int b1 = h.c.state;
    const double from = h.t;
    h.Frames(800, Reading(Direct::Counted, 10.0, 0.0));
    int at = -1;
    for (const std::string& l : h.log)
        if (at < 0 && strstr(l.c_str(), "checked by its direct reading from here on")) at = (int) std::lround((atof(l.c_str()) - from) / 0.025);
    Ok(b1 == lowlat::Check::B1 && at == 0 && h.offs == 0 && h.Count("is kept: frame") == 0 && h.Count("is kept (direct)") == 1,
       "readings in B1 (state %d): the direct reading after %d frames, %d frames without the wait, %d verdicts of the other check", b1, at, h.offs,
       h.Count("is kept: frame"));
}
#endif

int main()
{
#ifdef PACE_TEST_BEFORE
    printf("pace_test: the arithmetic of main 37f1de3 with the lowlat_check.h it is built against\n");
#else
    printf("pace_test: shim/src/dll/AutoPace.h and common/lowlat_check.h against a simulated game\n");
#endif
    Before();
#ifndef PACE_TEST_BEFORE
    Night20261208();
    Margins();
    NoCutWhereNothingCosts();
    Ceiling();
    LongerAgain();
    SceneChange();
    BackAndForth();
    MarginStays();
    InsidePresent();
    DisplayRate();
    GpuSide();
    DirectRule();
    DirectVerdicts();
    DirectGames();
    DirectAb();
    DeckSteady();
    DeckNoisyCost();
    DeckFallback();
    DeckStamps();
    DeckLimitOnset();
    DeckLimitStood();
    if (g_fails) printf("pace_test: %d of %d checks FAILED\n", g_fails, g_checks);
    else printf("pace_test: all %d checks passed\n", g_checks);
#endif
    return g_fails ? 1 : 0;
}
