// AutoPace.h - the arithmetic of the low latency's wait for a game's own XeSS-FG (IGDEXT_XELL_CAP=auto): how long a
// frame waits in xellSleep before its simulation may start. XellHook.cpp's AutoPaceWait gives it the clock and
// XeLL's frame reports, makes the wait and writes the log; shim/test/pace_test.cpp runs it against a simulated game.
// Header only, and nothing of Windows in it.
//
// A frame should reach the GPU when the GPU gets free, not wait there. The GPU is free at the end of the newest
// finished frame + the frames in flight x a frame's time; the frame's simulation starts its CPU time before that. The
// CPU time is the time without a queue (a queue adds its wait to it): the lowest simulation -> render submit of the
// 64 frames XeLL reports, after a start with kStartCpuMs that drains the queue. The frame time is the interval of
// those reports, never above the one learned without a wait: under the wait the interval follows the wait, and
// following it upwards would drift. It goes up only when a queue shows that the GPU got slower, and follows a lighter
// scene down. The wait counts from the newest real completion, so a heavier scene moves every start with it.
// The wait is checked (chk, common/lowlat_check.h): now and then it is left out for some frames, and it stays only if
// the frame time is no longer with it and the latency (XeLL's simulation start -> present end) is lower. A wait that
// cost is shortened: every frame starts chk.shortMs earlier. After frames without the wait, the CPU time learned
// before them is used until the reports are of frames with the wait again.
//
// "The end of a frame" is XeLL's present-end stamp, the moment the game's Present returned. While vkd3d-proton's
// swap chain holds Present back until the GPU has finished the Presents before it (its frame latency, 3 unless
// FgLatency.h raises it), that moment follows the GPU. With a larger frame latency it is the end of the game's own
// work for the frame, and what the wait then lines a frame up with is the game's render thread, which takes the
// next frame when that Present has returned. The latency figure ends at the same stamp.
//
// The CPU term and the pacer's own queue (ownQueue). A frame that is started earlier on purpose, by the margin of
// IGDEXT_XELL_CAP=auto:<ms> or by what the check cut, waits for the render thread that much longer, and that wait is
// in its simulation -> render submit. As long as the start is earlier by less than the prediction is off anyway,
// some frame of the 64 still has no queue and the lowest value stays the CPU time. Past that every frame has one,
// the lowest value takes it for CPU time, the next frames start earlier by as much again, and so on until no wait
// is left (Wuthering Waves at night, 2026-12-08: a cut of 7.4 ms, the lowest simulation -> render submit from 11 to
// 38 ms within 8 s, the latency from 38 to 64 ms; a margin of 2 ms held). So a rise of the lowest value by no more
// than the frames of the reports were started early is taken for the pacer's own queue, and the CPU term stays. A
// larger rise is real (or the frame time is too low, which makes every frame early: the queue rule below), and a
// fall is taken as it is. Without a margin and without a cut this is the lowest value itself, as it always was.
// The first value of the term is a guess (kStartCpuMs), and the term comes down from it window by window where a
// game needs less; a margin that starts the frames earlier is therefore held back until the term has not fallen
// for kKnownFrames frames (a few seconds after frame generation came on). From then on it stays (knownOnce): the
// term goes on falling now and then, whenever one frame is a little faster than the fastest of the 64 before it.
// What it cannot see: while the start is earlier than the prediction's spread, the reports hold no frame without a
// queue, so the CPU time can move by up to that earliness in either direction unnoticed.
//
// What the check cuts here (kCutCost, kCutMaxMs, kCutSumMs, kRegimeFrame). The wait lines the fastest frame of the
// last 64 up with the render thread; a typical frame needs 1.6 - 2 ms more and comes that much late. While Present
// waited for the GPU that lateness was inside that wait, with or without the pacer. With a larger frame latency it
// leaves the GPU dry and shows as frame time: 0.65 and 0.88 ms in the same night scene, where a start 2 ms earlier
// cost nothing and gave a latency of 39 - 40 ms in place of 37 - 38. That cost is the mean of the lateness and the
// start has to cover its upper part, so a cut is 2.5 x the cost (1.6 and 2.2 ms for those two), 1 ms at least and
// 2 ms at most; all cuts together take 3 ms at most (one whole cut and a smallest one; it also stays below the
// 4 ms of the queue rule). By day the same wait cost nothing (the frame time it plans with is a little below the
// real one there, which starts every frame early by itself), and a fixed 2 ms earlier would have cost those 2 ms of
// latency for nothing. The frame time is 6 - 8 % longer at night, and the wait itself only 2 ms: a check is due
// when the frame time has moved by 5 % since the last one.
//
// The time inside Present (lateMs; kLate*). The wait lines a frame's render submit up with the return of the Present
// before it. Where the render thread needs less than a frame time from there to its own Present, that call comes
// early and stands: XeSS-FG at 4x and above lets it return only when the frame before has been presented, a fourth
// of a frame after the GPU finished that frame's first generated image (Wuthering Waves 4x on an Arc B390 at 22 W,
// 2026-12-16: 6 to 8.5 ms of a 28 to 31 ms frame in the median, and the GPU got the frame's command lists 9.7 ms and
// more before it needed them). That time is a queue like the one in front of the render thread, and the latency has
// it. So every frame starts lateMs later. A Present takes some time even when it does not stand, for XeSS-FG's own
// work in it (1.8 ms in that game, 2.2 to 2.7 ms in Death Stranding 2): the floor, one of the shortest Presents of
// the reports (the fourth of 64: a single odd frame must not set it), which comes down at once and up by 0.2 % of
// the difference a frame. lateMs steers the lower fifth of the reports' Presents (four frames of five stood longer)
// to the floor + kLateKeepMs: each frame it moves by kLateGain of what that fifth is off, by kLateUpMs at most
// upwards, and never passes kLateMaxShare of the frame time. Not the shortest Present: a frame that needs longer
// than the others comes late for its Present in any case, with or without this (the wait above plans with the
// fastest frame's CPU time). A frame that comes after its Present could have returned makes that Present late, and
// costs frame time only when the GPU runs dry behind it. When the newest kLateNow Presents no longer stand (their
// median within kLateGoneMs of the floor: a heavier scene for the render thread), lateMs comes down by kLateDownMs
// a frame, without waiting for the reports to fill with such frames. A Present that never stands (no frame
// generation's wait, no queue of the display) is at its floor in every frame and leaves lateMs at 0, and reports
// without a present start do too.
// It acts only where that wait of XeSS-FG's exists, with kLateGenFrames generated frames a rendered frame and more
// (genFrames: what XeSS-FG tells the driver before a frame's first Present). Below that a Present stands only for
// the display (V-Sync, a frame limit), and what a frame may start later then depends on when the GPU gets free for
// it, which the reports do not say (the FSR routes' wait measures it on the game's queue, ffxfg/ffx_xefg_lowlat.cpp).
// Measured on an Arc B390, frame start to the end of its Present: Wuthering Waves 4x 0.9 to 3.0 ms less (the term
// on and off in turn within a launch; the more, the longer the Presents stood in that launch), Death Stranding 2 4x
// 4.4 ms less, Cyberpunk 2077 4x 4.4 ms less (its benchmark, six launches with the term and six without). It costs
// 0.6 to 0.7 % of the frame rate (Cyberpunk 2077: 173.7 against 174.8 fps). In Death Stranding 2 the time inside
// Present hardly moves at first: the frame has another wait before its Present, which shrinks first. Left on there,
// lateMs settles at about 10 ms of a 42 ms frame, and the frame start to Present end at 36 to 38 ms instead of 47.
//
// The display's rate (capHz; IGDEXT_XELL_HZ, off unless set). Frame generation can make more images than the
// display has refreshes (Cyberpunk 2077 4x on an Arc B390 at 35 W: 174 images a second for 144 refreshes), and the
// ones over are never shown, in a pattern that beats. With a rate, a frame starts no sooner than
// (genFrames + 1) refreshes, and kCapOver more, after the frame before it started: the game makes exactly the
// images the display takes. It is a floor under the wait above, whatever that wait says and whether the check
// leaves it out; the check and the time inside Present work on as before with the part of a wait that is not the
// floor's (a frame that the floor holds back comes late for the render thread on purpose, and its Present does not
// stand). Without a rate, and with one the game does not reach, every wait is as it was.
#pragma once
#include "../../../common/lowlat_check.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

// xellGetFramesReports: per-frame time stamps (ns) XeLL collects. A frame that is not finished has no prE yet.
#pragma pack(push, 8)
struct XellFrameReport { uint32_t id; uint64_t simS, simE, rsS, rsE, prS, prE, r1, r2, r3, r4, r5; };
#pragma pack(pop)

struct AutoPace
{
    static constexpr double kCutCost = 2.5, kCutMaxMs = 2.0, kCutSumMs = 3.0, kRegimeFrame = 0.05;
    static constexpr double kStartCpuMs = 10, kQueueMs = 4, kCpuFloorMs = 0.5;
    static constexpr int kStartFrames = 90, kQueueFrames = 30, kKnownFrames = 64;
    static constexpr double kLateKeepMs = 1.25, kLateGain = 0.02, kLateUpMs = 0.04, kLateDownMs = 0.25, kLateGoneMs = 0.3, kLateMaxShare = 0.3;
    static constexpr int kLateFrames = 32, kLateNow = 8, kLateGenFrames = 3;
    static constexpr double kCapOver = 1.004;
    enum { kRing = 128 };

    // the caller's
    lowlat::Check chk;         // the check of the wait (IGDEXT_XELL_CHECK=0: chk.on = false)
    double marginMs = 0;       // IGDEXT_XELL_CAP=auto:<ms>: every frame starts this much earlier (later if negative)
    bool ownQueue = true;      // false: the CPU term as it was before 2026-12, the lowest value whatever the start
                               // (only the test sets it, to show what the rule above is for)
    bool late = true;          // IGDEXT_XELL_LATE=0: the time inside Present stays where it is (lateMs stays 0)
    int genFrames = 0;         // generated frames a rendered frame, as XeSS-FG last told the driver (0: not told)
    double capHz = 0;          // IGDEXT_XELL_HZ: no more images a second than this, genFrames + 1 a rendered frame (0: no such floor)
    double lastCapMs = 0, waitedCapMs = 0, sumCap = 0;   // what the floor added to the last wait, to the one before, and for the log
    double lateMs = 0;         // every frame starts this much later: what its Present would stand otherwise
    double inPresentLow = -1, inPresentMed = -1;   // of the reports' finished frames: the lower fifth and the median, ms; -1: not known
    double inPresentNow = -1;  // the median of the newest kLateNow
    double inPresentFloor = -1;   // what a Present takes when it does not stand: among the shortest, coming up slowly
    double sumLate = 0, sumInPresent = 0; int nInPresent = 0;   // for the log

    double gHist[3] = { 0, 0, 0 }; int gN = 0, since = 0; double uncappedMs = 0;
    double cpuBase = 1e9, cpuKept = 0; int queued = 0, waitRun = 0;
    double sumSleep = 0, sumSpin = 0, sumFrame = 0, sumLat = 0; int nCalls = 0, slept = 0, nFrame = 0, nLat = 0;
    double lastLeft = 0, lastG = 0, lastCpu = 0, lastWaitMs = 0; uint32_t lastQ = 0, latTop = 0;
    uint64_t lastNs = 0;
    int fgSaid = -1, clockSaid = 0;
    bool ownSaid = false;
    int known = 0;             // frames in a row in which the CPU term did not fall: it counts as known from kKnownFrames on
    bool knownOnce = false;    // ... that has been so once since frame generation came on: a margin is released then, and stays
    // of the call under way
    uint64_t nowNs = 0; double dtMs = 0, waitedMs = 0; uint32_t cur = 0;
    // what each frame was started with: how much earlier than its CPU time before the render thread gets free
    // (the margin and the check's cuts, less what it came too late for), and the wait that was made
    struct Started { uint32_t id; float early, wait; };
    Started ring[kRing] = {};

    AutoPace()
    {
        chk.cutCost = kCutCost; chk.cutMaxMs = kCutMaxMs; chk.cutSumMs = kCutSumMs; chk.regimeFrame = kRegimeFrame;
    }

    void Forget(bool all)
    {
        uncappedMs = 0; gN = 0; since = 0; waitRun = 0; cpuBase = 1e9; queued = 0;
        lateMs = 0; inPresentLow = inPresentMed = inPresentNow = inPresentFloor = -1;
        if (all) { cpuKept = 0; known = 0; knownOnce = false; }
        chk.Reset(all);
    }

    // A call of xellSleep at `now` (ns). fgOn: frame generation runs (XeSS-FG's own switch first, XeLL's otherwise;
    // neither seen = off, `source` names which); reports: XeLL has frame reports. False: nothing more for this frame.
    bool Start(uint64_t now, bool fgOn, bool reports, const char* source, lowlat::LogFn log)
    {
        if ((int) fgOn != fgSaid)
        {
            fgSaid = fgOn;
            log("low latency: %s (frame generation %s, %s)", fgOn ? "frames are held back in xellSleep" : "no wait", fgOn ? "on" : "off", source);
        }
        nowNs = now;
        dtMs = lastNs ? (double) (nowNs - lastNs) / 1e6 : 0;   // this frame: from the xellSleep before to this one
        waitedMs = lastWaitMs;                                  // ... and the wait that was in it
        waitedCapMs = lastCapMs; lastCapMs = 0;                 // ... and what of it was the display's rate
        lastNs = nowNs; lastWaitMs = 0;
        if (!fgOn || !reports) { Forget(true); lastNs = 0; return false; }
        return true;
    }

    // The 64 reports as they are now, for the frame xellSleep was called with: the wait before its simulation may
    // start, in ms (0: none). Negative: nothing to say yet (the frame time is still being learned, a loading screen,
    // reports that do not fit); the caller then leaves out Slept and Done.
    double Wait(const XellFrameReport* r, uint32_t frame, lowlat::LogFn log)
    {
        uint32_t top = 0, low = 0xFFFFFFFFu; uint64_t topE = 0, topS = 0, lowE = 0; double cpuMin = 1e9;
        double early = 0;   // the most that a frame of these reports was started early on purpose
        cur = frame;
        for (int i = 0; i < 64; ++i)
        {
            if (!r[i].id || !r[i].prE) continue;   // not finished yet: frames in flight
            // a report with the submit right after the simulation start (menus, resizes, skipped frames) would set the CPU
            // time near 0 for 64 frames and make every start wait too long
            if (r[i].simS && r[i].rsS > r[i].simS)
            {
                const double c = (r[i].rsS - r[i].simS) / 1e6;
                if (c >= kCpuFloorMs && c < 1000 && c < cpuMin) cpuMin = c;
            }
            if (r[i].id > top) { top = r[i].id; topE = r[i].prE; topS = r[i].simS; }
            if (r[i].id < low) { low = r[i].id; lowE = r[i].prE; }
            const Started& s = ring[r[i].id % kRing];
            if (ownQueue && s.id == r[i].id && s.early > early) early = s.early;
        }
        if (!top || top == low || topE <= lowE || frame <= top || frame - top > 16) return -1;
        // the latency of the newest finished frame (XeLL's simulation start -> present end), each frame once
        double latMs = 0;
        if (top != latTop && topS && topE > topS && topE - topS < 1000000000ull) { latMs = (double) (topE - topS) / 1e6; latTop = top; }
        const double gMs = (topE - lowE) / 1e6 / (top - low);
        if (gMs > 150) { Forget(false); return -1; }   // a loading screen
        if (uncappedMs <= 0)
        {
            // learn the frame time before any wait: three intervals 30 frames apart within 3 %
            if (++since < 30) return -1;
            since = 0;
            gHist[gN++ % 3] = gMs;
            if (gN < 3) return -1;
            const double hi = std::max({ gHist[0], gHist[1], gHist[2] }), lo = std::min({ gHist[0], gHist[1], gHist[2] });
            if (hi < lo * 1.03) { uncappedMs = (gHist[0] + gHist[1] + gHist[2]) / 3; log("low latency: frame time %.2f ms without a wait, frame %u", uncappedMs, frame); }
            return -1;
        }
        const bool started = waitRun >= kStartFrames && cpuMin < 1e8;
        if (started)
        {
            // The wait makes the interval longer but never simulation -> submit; a queue does. So the CPU time over its lowest
            // recent value is the queue. That value rises by 0.2 % of the gap per frame, so a cheap moment (a menu, a cut
            // scene) is forgotten while a queue, which builds within a second or two, still stands out; frames far over the
            // frame time (hitches, menus) do not move it. A queue that the frames' own early start explains is none.
            if (gMs < uncappedMs * 1.3) cpuBase = cpuMin < cpuBase ? cpuMin : cpuBase + (cpuMin - cpuBase) * 0.002;
            // the minimum of all 64 for 30 frames: a short window (8 frames) took the game thread's own variation in
            // CPU-limited scenes for a queue and cost frame rate
            if (cpuMin > cpuBase + kQueueMs + early && gMs > uncappedMs)
            {
                if (++queued >= kQueueFrames) { log("low latency: a queue of %.1f ms over %.1f, frame time %.2f -> %.2f ms", cpuMin - cpuBase, cpuBase, uncappedMs, gMs); uncappedMs = gMs; queued = 0; }
            }
            else queued = 0;
            if (gMs < uncappedMs) uncappedMs = std::max(gMs, uncappedMs * 0.999);   // a lighter scene
            // the CPU term: the lowest value, unless it is above the term by no more than the frames were early (the
            // top of this file)
            const double had = cpuKept > 0 ? cpuKept : kStartCpuMs;
            const bool own = cpuMin > had && cpuMin <= had + early;
            if (own && !ownSaid)
                log("low latency: the lowest simulation -> render submit is %.1f ms, %.1f over the CPU time, and the frames were started up to %.1f ms "
                    "early: their own queue, the CPU time stays %.1f ms",
                    cpuMin, cpuMin - had, early, had);
            ownSaid = own;
            cpuKept = own ? had : cpuMin;
            // known: it has not fallen for kKnownFrames frames (the first value is kStartCpuMs, a guess, and the term
            // comes down from it over some windows where the game needs less). Once (knownOnce): the term also falls
            // later, by itself, whenever a frame is a little faster than the fastest of the 64 before it, and a margin
            // that was held back again each time was missing in one frame of ten (2 ms in Wuthering Waves' frames;
            // more often with a smaller margin), and said so in the log every 20 - 30 s.
            if (cpuKept < had - 0.05) known = 0;
            else if (known < kKnownFrames && ++known == kKnownFrames && !knownOnce)
            {
                knownOnce = true;
                if (ownQueue && marginMs > 0)
                    log("low latency: the CPU time is %.1f ms; every frame starts %.1f ms earlier from here on (IGDEXT_XELL_CAP=auto:%g)", cpuKept, marginMs, marginMs);
            }
        }
        const double g = gMs < uncappedMs ? gMs : uncappedMs;
        // XeLL's stamps and the caller's clock must be one clock, or the wait would be a constant at its limit
        if ((double) nowNs - (double) topE > 1e9 || (double) topE - (double) nowNs > 1e9)
        { if (clockSaid++ < 3) log("low latency: newest finished frame %.0f ms from now (a stall, or another clock), no wait", ((double) nowNs - (double) topE) / 1e6); return -1; }
        const uint32_t q = frame - top - 1;
        // the reports are of frames with the wait only kStartFrames frames after it came (back): until then the CPU time
        // learned before, or kStartCpuMs the first time
        const double cpuMs = started ? cpuKept : cpuKept > 0 ? cpuKept : kStartCpuMs;
        // A margin that starts the frames earlier waits until the CPU term is known the first time: while the term
        // still comes down from its first guess, a queue that the margin makes could not be told from CPU time.
        const double held = ownQueue && marginMs > 0 && !knownOnce ? marginMs : 0;
        const double aheadMs = marginMs + chk.shortMs - held;   // as the check has it now: Frame below may change it for the next frame
        // The time inside Present of the reports' finished frames (the top of this file): its lower fifth, its median,
        // and the median of the newest ones. lateMs moves only while this frame has the wait and the start is over
        // (kStartFrames; kLateFrames more, so that the newest reports are of frames with the wait).
        {
            double b[64], now[16]; int nb = 0, nn = 0;   // now: kLateNow of them
            for (int i = 0; i < 64; ++i)
            {
                if (!r[i].id || !r[i].prE || !r[i].prS || r[i].prE < r[i].prS || r[i].prE - r[i].prS >= 1000000000ull) continue;
                const double d = (double) (r[i].prE - r[i].prS) / 1e6;
                b[nb++] = d;
                if (top - r[i].id < (uint32_t) kLateNow && nn < kLateNow) now[nn++] = d;
            }
            if (nb >= kLateFrames)
            {
                std::sort(b, b + nb);
                std::sort(now, now + nn);
                inPresentLow = b[nb / 5]; inPresentMed = b[nb / 2]; inPresentNow = nn >= kLateNow / 2 ? now[nn / 2] : -1;
                const double low = b[nb / 16];
                inPresentFloor = inPresentFloor < 0 || low < inPresentFloor ? low : inPresentFloor + (low - inPresentFloor) * 0.002;
                sumInPresent += inPresentMed; ++nInPresent;
                if (late && genFrames >= kLateGenFrames && started && waitRun >= kStartFrames + kLateFrames)
                {
                    if (inPresentNow >= 0 && inPresentNow < inPresentFloor + kLateGoneMs) lateMs -= kLateDownMs;
                    else lateMs += std::max(-kLateDownMs, std::min(kLateUpMs, kLateGain * (inPresentLow - inPresentFloor - kLateKeepMs)));
                    lateMs = std::max(0.0, std::min(lateMs, g * kLateMaxShare));
                }
            }
            else inPresentLow = inPresentMed = inPresentNow = -1;
            if (!late || genFrames < kLateGenFrames) lateMs = 0;
        }
        const double asked = ((double) topE - (double) nowNs) / 1e6 + q * g - cpuMs - marginMs - chk.shortMs + lateMs;
        const double leftMs = held > 0 ? asked + held : asked;
        lastLeft = leftMs; lastG = g; lastQ = q; lastCpu = cpuMs;
        double sleepMs = leftMs < 0 ? 0 : leftMs > g * 2 ? g * 2 : leftMs;
        // the check: may this frame wait? (not asked during the very first start: the CPU time is a guess there)
        if (chk.Frame((double) nowNs / 1e9, dtMs, waitedMs - waitedCapMs, latMs, started || cpuKept > 0, log)) ++waitRun;
        else { sleepMs = 0; waitRun = 0; queued = 0; }
        // the display's rate (the top of this file): the frame before started dtMs - waitedMs before this call
        if (capHz > 0 && genFrames > 0 && dtMs > 0)
        {
            const double floorMs = (genFrames + 1) * 1000.0 / capHz * kCapOver - (dtMs - waitedMs);
            if (floorMs > sleepMs) { lastCapMs = floorMs - sleepMs; sleepMs = floorMs; }
            sumCap += lastCapMs;
        }
        sumLate += lateMs;
        if (dtMs > 0 && dtMs < 250) { sumFrame += dtMs; ++nFrame; }
        if (latMs > 0) { sumLat += latMs; ++nLat; }
        // this frame starts sleepMs from now; with its CPU time it would be just in time leftMs + aheadMs from now
        Started& s = ring[frame % kRing];
        s.id = frame; s.early = (float) std::max(0.0, leftMs + aheadMs - sleepMs); s.wait = 0;
        return sleepMs;
    }

    // the wait as it was made (ms), and how much of it was spun
    void Slept(double waitMs, double spinMs)
    {
        sumSpin += spinMs;
        lastWaitMs = waitMs;
        sumSleep += lastWaitMs; ++slept;
        if (ring[cur % kRing].id == cur) ring[cur % kRing].wait = (float) waitMs;
    }

    // the end of a call that Wait did not answer with a negative number
    void Done(lowlat::LogFn log)
    {
        if (++nCalls == 300)
        {
            // as the FSR routes' line in ffx_xefg.log: how often and how long the frames waited, the frame time, the latency
            log("low latency: waited in %d of %d frames, %.1f ms each; frame %.2f ms; start -> present end %.1f ms (%d frames); last: %.1f ms left, "
                "%u in flight, frame %.2f ms (without a wait %.2f), cpu %.1f ms, %.2f ms spun",
                slept, nCalls, slept ? sumSleep / slept : 0.0, nFrame ? sumFrame / nFrame : 0.0, nLat ? sumLat / nLat : 0.0, nLat, lastLeft, lastQ,
                lastG, uncappedMs, lastCpu, slept ? sumSpin / slept : 0.0);
            if (nInPresent)
                log("low latency: inside Present %.1f ms a frame (the median of the reports' frames; four of five over %.1f now, %.1f when it does not stand); the frames start %.1f ms later for it%s",
                    sumInPresent / nInPresent, inPresentLow, inPresentFloor, sumLate / nCalls,
                    !late ? " (IGDEXT_XELL_LATE=0)" : genFrames < kLateGenFrames ? " (only at 4x and above)" : "");
            if (capHz > 0)
                log("low latency: no more than %.1f images a second (IGDEXT_XELL_HZ), %d a rendered frame: the frames started %.2f ms later for it",
                    capHz / kCapOver, genFrames + 1, sumCap / nCalls);
            nCalls = slept = nFrame = nLat = 0; sumSleep = sumSpin = sumFrame = sumLat = 0;
            sumLate = sumInPresent = sumCap = 0; nInPresent = 0;
        }
    }
};
