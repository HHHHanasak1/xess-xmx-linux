// lowlat_check.h - the check of the low latency's wait, shared by the three frame generation paths:
//   shim/src/dll/XellHook.cpp   a game's own XeSS-FG (AutoPaceWait: the wait is in xellSleep)
//   ffxfg/ffx_xefg_lowlat.cpp   the FSR routes and OFLOW_FG (LatHold: the wait is in Present)
// Header only; needs <algorithm>, <cmath>, <cstdio> and a printf-like log function.
//
// Both pacers hold the game back where a frame starts, by what their measurements say the frame is early. Those
// measurements do not show everything a frame can wait for (a game's render work may wait for its own compute queue
// in the middle of a frame, XeSS-FG's later images wait for the display), so the wait has to show two things itself:
// that it costs no frame rate, and that it lowers the latency.
//
// The wait is on from the start. A check takes three windows of kFrames frames each: with the wait (B1), without it
// (A, after kSettleOff frames), with it again (B2, after kSettleOn frames). The frame time with the wait is the mean of
// B1 and B2, so a scene that gets steadily heavier or lighter during the check cancels out. A check takes the wait
// away only while the frame time is steady: kWindows windows with the wait in a row, and the two halves of each,
// within kSteady x the limit of each other. And it counts only if B1 and B2 agree (within kDrift x the limit): a
// scene that changes says nothing about the wait, and the check is put off (kRetryS seconds, twice as long each
// time, kRetryMaxS at most).
//   - cost = frame time with the wait - frame time without. The limit is kCost of the frame time (kCostMs at least);
//     a verdict on the cost takes the caller's abCost of it instead (kCost as made; both callers set kAbCost, see
//     "Where no reading comes" below).
//   - gain = latency without the wait - latency with it (the caller's figure: frame start -> end of its present).
// The wait is kept if the cost is within the limit and the gain is at least kGain of the wait (less kGainMs, what
// the figure varies by). One check alone does not take the wait away: the frame time of a game that stands still
// moves by a few tenths of a millisecond within seconds, so a second check, right after it, has to say the same.
// Then a wait that costs is
// shortened (as if its cost grew with its length, by kLessMs at least) and checked again at once; when less than
// kMinMs would be left of it, or when it does not lower the latency, there is no wait for kOffS seconds, twice as
// long each time, kOffMaxS at most. A kept wait is checked again kAgainS seconds after the first time (right after
// a loading screen the frame time still settles), then every kEveryS seconds, and when the wait has become much
// longer or shorter than it was at the last check (kRegime, kRegimeS apart at least). Kept again, a shortened wait
// gets kLongerMs longer.
//
// How much shorter a wait that costs gets is the caller's choice (cutCost, cutMaxMs, cutSumMs; regimeFrame for an
// earlier check after the scene changed), and so is the limit of the verdicts (abCost). With the members as they are
// made, everything is as described above: LatHold sets abCost only. AutoPaceWait sets them all (shim/src/dll/AutoPace.h
// has the numbers and where they come from): there the cost is not spread over the wait's length. It is the lateness
// of the frames that need more CPU time than the fastest one, a millisecond or so at the end of the wait, and a cut by
// the wait's length took 7.4 ms of 13.6 for a cost of 0.65 ms (Wuthering Waves at night, 2026-12-08). So that cut is a
// multiple of the cost that was measured, with a ceiling for one cut and for all of them together; a kept wait gets
// longer again only at the regular checks, not at the confirmation right after a cut, and a wait that was made longer
// is checked again after kAgainS, so that a step back that costs is undone within a minute and not after kEveryS.
//
// The direct reading (IGDEXT_XELL_CHECK=1, the default, wherever the caller's GPU side gives one). A check that
// takes the wait away judges whatever the scene does during its windows: a cutscene that a game holds at its own
// frame rate shows no gain in latency and switches the wait off for minutes, a light menu cuts it, and the wrong
// state lasts into the play after it (a cut grows back by kLongerMs in kEveryS). Where the GPU's side is watched
// (shim/src/dll/GpuSide.cpp for a game's own XeSS-FG, LatGpu and HookEcl in ffxfg/ffx_xefg_lowlat.cpp on the FSR
// routes), each frame says itself what its wait cost: a wait costs frame rate only where it makes the frame's work
// reach an idle GPU (before the frame's first work, or between its submissions), and the rest of it is time the
// frame would otherwise have stood in a queue. Attribute below works that out for one frame:
//   - the pieces of the frame's work: when each reached the game's queue and how long the GPU worked on it (a sampled
//     frame: every submission; any other: the game's work up to its Present and XeSS-FG's work in it), and when the
//     GPU was through with everything before the frame (free);
//   - delay: how much earlier the work would have come without the wait (the caller's: the wait, less what the
//     frame would have waited for anyway, the render thread for a game's own XeSS-FG);
//   - the GPU's idle in the frame as it was (I0) and with every piece `delay` earlier (I1). The wait made I0 - I1 of
//     it, and that is a cost only if the GPU would then have had no idle in the frame (I1 <= kIdleMs): the GPU was
//     what paced the frames. Otherwise something else paced them as well (the render thread, XeSS-FG's hold of
//     Present, the display), the GPU had time to spare without the wait, and the frame is left out (Paced).
// Before that the callers leave out every frame whose start the wait did not gate: no wait in it (NoWait), a frame
// cap held it (Cap: XeLL's interval, or the display's rate of AutoPace.h), it came late for the render thread by more
// than the wait (Cpu: the game thread's own time or its own frame limit; on the FSR routes, where no render thread is
// seen, a frame whose work reached an idle GPU by more than the wait and was not held up in front of its Present),
// or stamps are missing (NoData). And after it, a frame whose Present stood (it was early for its release) while the
// GPU waited for its first work (Paced): the release came after the GPU had been idle, so the display or a frame
// limit gave it (FIFO, SteamOS's limit). A wait that starts frames later by what their Present would stand only moves
// that idle to before the frame's work; I1 alone would take it for the wait's.
// Every kDirectS seconds the counted frames give the cost (their mean idle before the work and before XeSS-FG's, plus
// the mean idle between the submissions of the window's sampled frames, which stand for the frames between them; each
// mean without the one frame that idled most), its noise (the standard error of the mean before the work, from the
// frames' own spread) and the gain = wait - cost. The verdicts are those of the A/B check with these figures: kept
// while the cost is within the limit; a cost over the limit by kCostNoise x its noise in two windows in a row (kDoubtS
// apart at most; each from its own frames, so that one odd sampled frame does not confirm itself) cuts the wait, by
// kDirectCut x the cost (or the caller's cutCost, with its ceilings), or switches it off as above. Without the noise a
// real cost a little under the limit crosses it in single windows: CONTROL Resonant 4x on an FSR route (2026-12-18)
// idled 0.20 ms a frame for the hold in 65 windows of play, 0.6 % of its 33 ms frame, 0.12 ms apart from window to
// window; 7 of them were over the limit of 0.33 ms, the largest 0.54 ms (under 0.33 + 2 x 0.12), and the launch wrote
// 7 "may cost". Two such windows in a row cut a hold by 1 ms each time, and on the FSR routes nothing grows it back
// there (no room: the frames' work came after the GPU got free now and then): with those figures the simulated game
// had 11 such pairs in 30 minutes. The A/B check (IGDEXT_XELL_CHECK=ab, the same scene) found 0.18 % (frame 33.06 ms
// with the hold, 33.00 without). A window needs kDirectMin counted frames
// (and, where the caller samples, kDirectMid sampled ones; at a low frame rate it goes on for up to kDirectMaxS), and
// they have to be half the frames with a wait and with stamps at least (the few counted frames of a window that is
// mostly capped are the first ones after the cap, no sample of it); the kDirectSettle frames after the wait changed
// are left out (they started before). A window in which half the frames whose GPU waited or more had their Present
// stand gives no verdict: the frames wait for a release the GPU does not give (the display, a frame limit), and those
// that came a little late for it show its slack, not the wait's cost (a simulated FIFO at 36 ms for a GPU that needs
// 31 counted 2.5 ms a frame in them, for a frame time 0.09 ms over the display's). On the FSR routes two such frames
// are enough (displayStood): LatHold's hold is in Present and takes the display's back-pressure up, so only a few
// frames still stand (SteamOS's limit at 40 on CONTROL Resonant 4x, 2026-12-20: 2 - 6 of 26 - 42 frames a window, and
// the GPU idled 2 - 3.7 ms a frame before the work; in play one at most, in 1 window in 100, of CONTROL Resonant and
// Resident Evil Requiem). No verdict comes in the first
// kDirectFirstS after the reading began (the pacer's own terms start from guesses: in the simulated game the first
// seconds' wait was 3 ms too long, and the cut stayed after it), nor kFirstS after a pause, a hitch or a time off, nor
// while the frame time is changing: the window's two halves, or the window and the one before, more than kSteady x
// the limit apart (as the A/B check asks of its windows: at the end of a cutscene the wait it had is too long for the
// play after it for a second or two, until the pacer has followed) and more than kSteadyNoise standard errors of that
// difference apart (from the frames' own spread). The A/B check's windows are 100 frames; a direct window's halves
// are some 24, and frames that vary as Wuthering Waves' do (1.5 - 1.9 ms from one to the next, the median of the
// windows) put two halves 0.41 - 0.53 ms apart by chance alone, 2 x the limit being 0.60 - 0.64 ms: in 4 launches of
// its 4x (2026-12-18) 67 of 281 windows of steady play gave no verdict for that, 7 with the standard errors as well.
// Nor while the wait itself moves: a window's wait more than kMove of the mean of the windows before (kMoveMs at least)
// from it, and kFirstS after such a window. Where a frame limit begins, the pacer follows it over seconds and its wait
// runs ahead of the frames for a while: SteamOS's limit at 40 on CONTROL Resonant 4x (an FSR route, 2026-12-19) took
// the hold from 15 to 26, 29 and 59 ms, the GPU idled 4.9 and 3.5 ms a frame before the work while the limit held the
// display, and the reading took that for the hold's cost: a cut of 8.8 ms, grown back 0.5 ms at a time over 2.5
// minutes. In the windows of steady play the wait stays within 8 % of that mean (Wuthering Waves 4x, Death Stranding 2
// 4x, 2026-12-19: 159 windows); the windows the rule holds back in those launches are the ends of pauses and frame
// limits. No window is without the wait. A cut grows back by kLongerMs once kRoomWindows windows in a row kept the wait
// and their frames' work stood kLongerMs + kRoomMs in the GPU's queue at the least (the lower tenth of the frames, and
// every sampled frame's submissions): there is room for a longer wait.
// Where no reading comes (the GPU's side is not watched, IGDEXT_XEFG_ASYNC, no stamps for kDirectStaleS seconds) the
// A/B check above runs, with kAbCost as the limit of its verdicts. In Wuthering Waves 4x, whose wait costs no frame
// time (2.5 ms of it taken away and given back in turns of 20 s: -0.06 %; the direct reading next to it: 0.00 - 0.11
// ms of idle a frame), that check read +0.94 % with a spread of 1.09 % (215 readings, 71 launches, 2026-12-15 - 18):
// half of them over 1 %, and two checks in a row over it in 43 of 144, each pair a cut. Over 2 % two in a row came
// only in a launch whose wait did cost (2.5 - 4 %: a first version of AutoPace.h's GPU side). When readings come
// while that check has not taken the wait away yet (B1), the direct reading takes over at once; a cut it gave stays,
// and a time off lasts until it ends. IGDEXT_XELL_CHECK=ab runs the A/B check, as it runs here, everywhere and writes
// the direct reading next to it, a line per window and one at each verdict, to compare the two in one launch.
// What the reading cannot see: a frame's work that waits for another queue (that wait looks like GPU time), idle
// between the submissions of a frame that is not sampled (the shim samples one in eight; the FSR routes none), and a
// game near the balance of render thread and GPU, where a wait that costs leaves the GPU idle without it as well. And
// what it leaves out: frames that come late for the render thread by more than their wait (Cpu), so a wait that costs
// there (a negative margin, auto:-<ms>) is never cut; and a frame whose Present stood while the GPU waited is taken
// for one the display paced, also where the release it waited for was XeSS-FG's hold after the GPU. The limits and the
// noise factors come from the figures above and the simulated game (shim/test/pace_test.cpp), not from a deck run of
// this version yet.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace lowlat
{
typedef void (*LogFn)(const char* fmt, ...);

// The direct reading of one frame (the top of this file): Counted, or why it is left out
struct Direct
{
    enum Why { Counted, NoWait, Cap, Cpu, Paced, NoData, kWhys };
    int why = NoData;
    double waitMs = 0;   // the wait in the frame
    double costMs = 0;   // Counted: the GPU's idle that the wait made, before the frame's first work and XeSS-FG's
    double midMs = -1;   // Counted, a sampled frame: ... between its other submissions (-1: not sampled)
    double roomMs = 0;   // Counted: the least time a piece of the frame's work stood in the GPU's queue (negative: the GPU waited for it)
    bool stood = false;  // Paced: its Present stood (it waited in front of it) while the GPU waited for its work
};

// A piece of a frame's GPU work: when it reached the game's queue, and how long the GPU worked on it (ms, one clock)
struct Piece { double at, busy; };

// A frame whose GPU idles less than this without the wait counts as one the GPU paces (ms)
constexpr double kIdleMs = 0.5;

// The GPU's idle in a frame whose work came in pieces, the GPU being through with everything before the frame at
// `free`, with every piece `shift` ms earlier. room: the least time a piece stood in the queue (negative: the GPU waited)
inline double Idle(const Piece* p, int n, double free, double shift, double* room)
{
    double t = free, idle = 0, least = 1e9;
    for (int i = 0; i < n; ++i)
    {
        const double at = p[i].at - shift;
        least = std::min(least, t - at);
        if (at > t)
        {
            idle += at - t;
            t = at;
        }
        t += std::max(0.0, p[i].busy);
    }
    if (room)
        *room = n ? least : 0;
    return idle;
}

// The rule of the top of this file for a frame whose start the wait gated: `delayMs` is how much earlier its work would
// have come without the wait. p: its pieces as finely as they are known; q (a sampled frame): the same frame as an
// unsampled one is seen, for the part of the cost before its first work and XeSS-FG's (the rest is midMs)
inline Direct Attribute(double waitMs, double delayMs, const Piece* p, int n, double free, const Piece* q, int nq)
{
    Direct d;
    d.why = Direct::Counted;
    d.waitMs = waitMs;
    const double i0 = Idle(p, n, free, 0, &d.roomMs);
    if (q)
        d.midMs = 0;
    if (delayMs <= 0 || i0 <= 0)
        return d;   // the work came no later for the wait, or the GPU never waited for it: queue time only
    const double i1 = Idle(p, n, free, delayMs, nullptr);
    if (i1 > kIdleMs) {
        d.why = Direct::Paced;   // the GPU had idle time in this frame without the wait as well
        d.midMs = -1;
        return d;
    }
    const double c = i0 - i1;
    if (q) {
        const double c2 = Idle(q, nq, free, 0, nullptr) - Idle(q, nq, free, delayMs, nullptr);
        d.costMs = std::min(c, std::max(0.0, c2));
        d.midMs = c - d.costMs;
    } else {
        d.costMs = c;
    }
    return d;
}

struct Check
{
    // the same on every path
    static constexpr int kFrames = 100, kSettleOff = 20, kSettleOn = 30, kWindows = 3;
    static constexpr double kCost = 0.01, kCostMs = 0.3, kGain = 0.5, kGainMs = 0.3;
    static constexpr double kAbCost = 0.02;   // the A/B check's limit of its verdicts where the callers run it (abCost)
    static constexpr double kSteady = 2.0, kDrift = 3.0;
    static constexpr double kFirstS = 5, kAgainS = 30, kEveryS = 600, kPutOffS = 5, kRetryS = 30, kRetryMaxS = 300;
    static constexpr double kOffS = 15, kOffMaxS = 300, kLessMs = 1.0, kMinMs = 1.0, kLongerMs = 0.5;
    static constexpr double kRegime = 0.5, kRegimeMs = 3.0, kRegimeS = 60;
    static constexpr double kNoWaitMs = 0.3;   // a wait below this is none
    static constexpr double kCutLeftMs = 0.25;   // with less than this left under cutSumMs, a wait is not cut any more
    static constexpr int kSlowFrames = 200;      // regimeFrame: the slow frame time counts from this many frames on
    // the direct reading (the top of this file)
    static constexpr double kDirectS = 1.5, kDirectMaxS = 6, kDirectStaleS = 10, kDoubtS = 10, kDirectCut = 2.5, kRoomMs = 2.0;
    static constexpr double kDirectFirstS = 10;   // no verdict this long after the direct reading came (kFirstS after a pause or off)
    static constexpr int kDirectMin = 20, kDirectMid = 3, kDirectSettle = 16, kRoomWindows = 4, kRoomN = 256;
    // standard errors: a change of the frame time, and a cost over the limit, have to be this far beyond their noise
    static constexpr double kSteadyNoise = 3, kCostNoise = 2;
    static constexpr double kMove = 0.25, kMoveMs = 2.0;   // the wait moves: this far from the windows before (the top)

    // The caller's choice, set before the first frame and kept by Reset. As they are made: the cut of the top of
    // this file, no ceiling, no check for a frame time that moved.
    double cutCost = 0;        // > 0: a wait that costs gets cutCost x that cost shorter (kLessMs at least), not by its length
    double cutMaxMs = 0;       // > 0: the most that one such cut takes
    double cutSumMs = 0;       // > 0: the most that all cuts together take (shortMs); past it the wait is off for a while
    double regimeFrame = 0;    // > 0: a check is also due when the frame time is this share beyond what the verdicts saw
    double abCost = kCost;     // the A/B check: a cost over this share of the frame time is one (both callers: kAbCost)
    int displayStood = 0;      // > 0: a window with this many frames whose Present stood is paced by the display
    // IGDEXT_XELL_CHECK: 1 the direct reading decides wherever the caller gives one (Add), the A/B check elsewhere;
    // 2 (=ab) the A/B check, and the direct reading in the log next to it; 0 the A/B check alone
    int direct = 1;
    bool directMid = false;    // the caller's readings have sampled frames (midMs): a verdict waits for kDirectMid of them

    enum State { Run, B1, A, B2, Off };
    int state = Run;
    double nextAt = -1;        // Run: the next check is due then (s); Off: the wait comes back then
    double lastAt = 0;         // the last verdict (s)
    int n = 0;                 // frames of the window so far; negative while it settles
    double sum[2] = {0, 0};    // frame time of the window's two halves
    double waitSum = 0, latSum = 0;
    int latN = 0;
    double b1 = 0, b1Wait = 0, b1Lat = 0, a = 0, aLat = 0;   // the windows done so far
    double before = -1;        // the window with the wait right before this one (< 0: none)
    int steadyN = 0;           // windows with the wait in a row that agree
    int b1LatN = 0, aLatN = 0;
    double frameMs = 0;        // the frame time, smoothed: a hitch is a frame over 1.5 x that
    double waitSlow = 0;       // the wait, smoothed
    double waitThen = -1;      // ... as it was at the last verdict
    double frameSlow = 0;      // the frame time, smoothed over some hundred frames (regimeFrame) ...
    int slowN = 0;             // ... and the frames it is of since a pause (it counts from kSlowFrames on)
    double frameLo = 0, frameHi = 0;   // the frame times with the wait that the verdicts saw: the last one's, widened by
                                       // those of the checks that the frame time asked for since (0: none yet)
    bool byFrame = false;      // the check under way is one the frame time asked for ...
    bool retry = false;        // ... and stays so when it is put off and started again
    double shortMs = 0;        // every frame starts this much earlier (what a wait that cost was shortened by)
    double idleSince = -1;     // shortened and not waiting since then (s)
    int fails = 0, kept = 0, putOff = 0, said = 0;
    bool doubt = false;        // the last check said that the wait costs or does not help: the next one has to agree
    bool longer = false;       // cutCost: the last verdict made the wait longer, the next one does not do it again
    bool on = true;            // false: no check, the wait is always allowed (the caller's switch)

    // The direct reading: a window of frames as the caller read them
    struct Win
    {
        double from = -1;      // when it began (s)
        int frames = 0, why[Direct::kWhys] = {}, nMid = 0;
        double wait = 0, cost = 0, mid = 0;   // sums over the counted frames (mid: the counted sampled ones) ...
        double costMax = 0, midMax = 0;       // ... and the largest of each: the mean leaves out the frame that idled most
        double costSq = 0;                    // ... and the sum of the squares of cost (its noise)
        float room[kRoomN];    // the counted frames' room ...
        int nRoom = 0;
        double roomMid = 1e9;  // ... and the least of the sampled ones
        int idle = 0, stood = 0;   // frames in which the GPU waited for the work, and of those, the ones whose Present stood
        double waitAll = 0;        // the wait of every frame with one and with stamps ...
        int nAll = 0;              // ... so many
        float dt[kRoomN];          // the frame times of the window (the caller's frames, start to start) ...
        int dtN = 0;               // ... so many
        void Dt(double ms)
        {
            if (dtN < kRoomN)
                dt[dtN++] = (float)ms;
        }
        // the mean frame time of the window and of its two halves (0: none), and their noise from the frames' own
        // spread: the standard error of the window's mean (se) and of the difference of the halves' (seHalves)
        void Frames(double& all, double& h0, double& h1, double& se, double& seHalves) const
        {
            const int m = dtN / 2;
            double s0 = 0, s1 = 0, q0 = 0, q1 = 0;
            for (int i = 0; i < dtN; ++i) {
                (i < m ? s0 : s1) += dt[i];
                (i < m ? q0 : q1) += (double)dt[i] * dt[i];
            }
            all = dtN ? (s0 + s1) / dtN : 0;
            h0 = dtN >= 2 ? s0 / m : 0;
            h1 = dtN >= 2 ? s1 / (dtN - m) : 0;
            const auto var = [](double s, double q, int k) {
                return k > 1 ? std::max(0.0, (q - s * s / k) / (k - 1)) : 0.0;
            };
            se = dtN > 1 ? std::sqrt(var(s0 + s1, q0 + q1, dtN) / dtN) : 0;
            seHalves = m > 1 && dtN - m > 1 ? std::sqrt(var(s0, q0, m) / m + var(s1, q1, dtN - m) / (dtN - m)) : 0;
        }
        void Add(const Direct& d)
        {
            frames++;
            why[d.why]++;
            if (d.stood) {
                stood++;
                idle++;
            }
            if (d.why != Direct::NoWait && d.why != Direct::NoData) {
                waitAll += d.waitMs;
                nAll++;
            }
            if (d.why != Direct::Counted)
                return;
            if (d.costMs > 0 || d.midMs > 0)
                idle++;
            wait += d.waitMs;
            cost += d.costMs;
            costSq += d.costMs * d.costMs;
            costMax = std::max(costMax, d.costMs);
            if (d.midMs >= 0) {
                nMid++;
                mid += d.midMs;
                midMax = std::max(midMax, d.midMs);
                roomMid = std::min(roomMid, d.roomMs);
            }
            if (nRoom < kRoomN)
                room[nRoom++] = (float)d.roomMs;
        }
        // enough frames for a verdict (where the caller samples, kDirectMid sampled ones)
        bool Enough(bool sampled) const { return why[Direct::Counted] >= kDirectMin && (!sampled || nMid >= kDirectMid); }
        // and they are most of the frames with a wait and with stamps: where the window is mostly of frames left out (a
        // cap, frames late by themselves), the few counted ones are no sample of it (the first frames after a cutscene)
        bool Most() const { return 2 * why[Direct::Counted] >= frames - why[Direct::NoWait] - why[Direct::NoData]; }
        // Half the frames in which the GPU waited for the work or more had their Present stand: the frames waited for a
        // release the GPU does not give (the display, a frame limit). The others then came a little late for that release,
        // and the GPU's idle in them is its slack too, not the wait's cost. Or, where the caller asks (displayStood),
        // that many frames stood at least.
        bool Display(int least) const { return stood > 0 && (2 * stood >= idle || (least > 0 && stood >= least)); }
        double RoomLow()   // the lower tenth of the counted frames' room, and no more than any sampled frame's
        {
            if (!nRoom)
                return -1e9;
            std::sort(room, room + nRoom);
            return std::min((double)room[nRoom / 10], roomMid);
        }
    };
    Win win;                   // the window under way
    Win abWin;                 // =ab: the readings during the windows with the wait of the A/B check under way
    double directAt = -1;      // the newest reading with stamps (s): the direct reading decides within kDirectStaleS of it
    bool directLive = false;   // ... and does now
    int skipN = 0;             // readings to leave out: frames that started before the wait changed
    int roomRun = 0;           // windows in a row that kept the wait and had room for a longer one
    double doubtAt = -1;       // when the direct reading first said that the wait costs (doubt)
    double holdUntil = -1;     // no verdict of the direct reading before then: the pacer's own measurements settle (s)
    double winFrame = 0;       // the frame time of the last window (0: none): a verdict needs the next one to agree ...
    double winSe = 0;          // ... and the standard error of that mean
    double winWait = 0;        // the wait of the windows before, a slow mean (0: none): a verdict needs the window's near
    int saidWin = 0;           // window lines written

    // frame generation went off (all = true), or a pause, a loading screen, a hitch: a check under way is dropped
    void Reset(bool all)
    {
        if (all) {
            const Check was = *this;
            *this = Check();
            on = was.on;
            cutCost = was.cutCost;
            cutMaxMs = was.cutMaxMs;
            cutSumMs = was.cutSumMs;
            regimeFrame = was.regimeFrame;
            abCost = was.abCost;
            displayStood = was.displayStood;
            direct = was.direct;
            directMid = was.directMid;
            return;
        }
        if (state == B1 || state == A || state == B2) {
            state = Run;
            nextAt = -1;   // due again at once, kFirstS after frames are steady again (Frame sets it)
        }
        retry = false;
        frameMs = 0;
        frameSlow = 0;
        slowN = 0;
        win = Win();
        abWin = Win();
        doubt = directLive ? false : doubt;
    }

    // The direct reading of a frame (the caller's, the top of this file), each frame once, before Frame: as soon as the
    // caller has it (a game's own XeSS-FG: when the GPU has finished the frame, a few frames later)
    void Add(double t, const Direct& d)
    {
        if (!on || direct == 0)
            return;
        if (d.why != Direct::NoData)
            directAt = t;
        if (direct == 2 && (state == B1 || state == B2))
            abWin.Add(d);
        if (skipN > 0) {
            skipN--;
            return;
        }
        if (win.from < 0)
            win.from = t;
        win.Add(d);
    }

    // The wait changed (a verdict of this check, or the caller's: AutoPace.h's GPU side): the readings start over
    void Changed()
    {
        win = Win();
        skipN = kDirectSettle;
        roomRun = 0;
    }

    // One frame. t: now (s); dtMs: this frame's time (start to start); waitedMs: the wait that was in it; latMs: the
    // latency of the newest frame that has one (<= 0: none); steady: the pacer's own measurements have settled.
    // Returns whether the pacer may wait now.
    bool Frame(double t, double dtMs, double waitedMs, double latMs, bool steady, LogFn log)
    {
        if (!on)
            return true;
        // (a check that takes the wait away hands over in B1, where it has not taken it away yet, or when it is over)
        if (direct == 1 && state != A && state != B2) {
            const bool live = directAt >= 0 && t - directAt < kDirectStaleS;
            if (live != directLive) {
                directLive = live;
                Changed();
                doubt = false;
                holdUntil = t + kDirectFirstS;
                if (live && state == B1)
                    state = Run;
                if (!live && state == Run)
                    nextAt = t + kFirstS;
                if (log)
                    log(live ? "low latency: the wait is checked by its direct reading from here on (the GPU's side, IGDEXT_XELL_CHECK)"
                             : "low latency: no direct reading of the wait for %.0f s: it is checked by taking it away now and then",
                        kDirectStaleS);
            }
            if (live)
                return FrameDirect(t, dtMs, waitedMs, steady, log);
        }
        const int was = state;
        const bool may = FrameAB(t, dtMs, waitedMs, latMs, steady, log);
        if (direct == 2) {
            if (was != Run && state == Run)
                abWin = Win();   // the check is over (its verdict wrote the direct reading) or was put off
            if (dtMs > 0 && dtMs < 250 && win.from >= 0)
                win.Dt(dtMs);
            if (win.from >= 0 && t - win.from >= kDirectS && (win.Enough(directMid) || t - win.from >= kDirectMaxS)) {
                DirectVerdict(t, true, log);
                win = Win();
            }
        }
        return may;
    }

private:
    // The A/B check (the top of this file)
    bool FrameAB(double t, double dtMs, double waitedMs, double latMs, bool steady, LogFn log)
    {
        if (!(dtMs > 0 && dtMs < 250) || !steady) {
            Reset(false);
            return state != Off || t >= nextAt;
        }
        const bool usable = frameMs > 0 && dtMs < 1.5 * frameMs;
        frameMs = frameMs > 0 ? frameMs + (dtMs - frameMs) * 0.1 : dtMs;
        if (usable || frameSlow <= 0) {
            frameSlow = frameSlow > 0 ? frameSlow + (dtMs - frameSlow) * 0.01 : dtMs;
            slowN++;
        }
        waitSlow += (waitedMs - waitSlow) * 0.05;
        const auto begin = [&](int st, int settle) {
            state = st;
            n = -settle;
            sum[0] = sum[1] = waitSum = latSum = 0;
            latN = 0;
        };
        // true when the window is full
        const auto window = [&]() {
            if (n < 0) {
                n++;
                return false;
            }
            if (usable) {
                sum[n < kFrames / 2 ? 0 : 1] += dtMs;
                waitSum += waitedMs;
                if (latMs > 0) {
                    latSum += latMs;
                    latN++;
                }
                n++;
            }
            return n >= kFrames;
        };
        const auto mean = [&]() { return (sum[0] + sum[1]) / kFrames; };
        switch (state) {
        case Run: {
            if (nextAt < 0)
                nextAt = t + kFirstS;
            if (shortMs > 0 && waitSlow < kNoWaitMs) {
                // shortened until nothing is left: a little longer again every kRegimeS seconds
                if (idleSince < 0)
                    idleSince = t;
                else if (t - idleSince > kRegimeS) {
                    shortMs = std::max(0.0, shortMs - kLongerMs);
                    idleSince = t;
                }
            } else {
                idleSince = -1;
            }
            if (waitSlow < kNoWaitMs)
                return true;   // nothing waits: nothing to check
            // due; or, kRegimeS after the last verdict at the earliest, the wait is another one than it was then, or
            // (regimeFrame) the frame time is: the scene changed, and what the last check found may not hold any more.
            // The frame time counts as another one when it is beyond all those the verdicts saw since the last check
            // it did not ask for: a game that goes back and forth between two scenes has each checked once, not at
            // every change
            const bool due = t >= nextAt, later = waitThen >= 0 && t - lastAt > kRegimeS;
            const bool waitMoved = later && std::abs(waitSlow - waitThen) > std::max(kRegimeMs, kRegime * waitThen);
            const bool frameMoved = later && regimeFrame > 0 && frameHi > 0 && slowN >= kSlowFrames &&
                                    (frameSlow > frameHi * (1 + regimeFrame) || frameSlow < frameLo * (1 - regimeFrame));
            if (due || waitMoved || frameMoved) {
                if (!retry)
                    byFrame = !due && !waitMoved;
                retry = false;
                before = -1;
                steadyN = 0;
                begin(B1, 0);
            }
            return true;
        }
        case B1:
            if (window()) {
                const double h0 = sum[0] / (kFrames / 2), h1 = sum[1] / (kFrames - kFrames / 2);
                const double limit = std::max(kCostMs, kCost * mean());
                if (std::abs(h1 - h0) > kSteady * limit || waitSum / kFrames < kNoWaitMs) {
                    // the frame time is changing (or the wait has gone): later, without having taken the wait away
                    state = Run;
                    nextAt = t + kPutOffS;
                    retry = true;
                    return true;
                }
                // steady in itself: it also has to agree with the windows right before it
                steadyN = before >= 0 && std::abs(mean() - before) <= kSteady * limit ? steadyN + 1 : 1;
                before = mean();
                if (steadyN < kWindows) {
                    begin(B1, 0);
                    return true;
                }
                b1 = mean();
                b1Wait = waitSum / kFrames;
                b1Lat = latSum;
                b1LatN = latN;
                begin(A, kSettleOff);
                return false;
            }
            return true;
        case A:
            if (window()) {
                a = mean();
                aLat = latSum;
                aLatN = latN;
                begin(B2, kSettleOn);
                return true;
            }
            return false;
        case B2:
            if (window()) {
                const bool may = Verdict(t, mean(), waitSum / kFrames, log);
                if (direct == 2)
                    DirectVerdict(t, false, log);   // the direct reading of the check's windows with the wait, next to its verdict
                return may;
            }
            return true;
        default:   // Off
            if (t < nextAt)
                return false;
            state = Run;
            nextAt = t + kFirstS;   // checked as soon as the wait is back and steady
            waitThen = -1;
            return true;
        }
    }

    bool Verdict(double t, double b2, double b2Wait, LogFn log)
    {
        const double with = (b1 + b2) / 2, waited = (b1Wait + b2Wait) / 2;
        // limit: what B1 and B2 may differ by; costLimit: what the cost may be (the caller's abCost)
        const double cost = with - a, limit = std::max(kCostMs, kCost * a), costLimit = std::max(kCostMs, abCost * a);
        const int latWithN = b1LatN + latN;
        const bool haveLat = latWithN >= kFrames && aLatN >= kFrames / 2;
        const double latWith = latWithN ? (b1Lat + latSum) / latWithN : 0, latWithout = aLatN ? aLat / aLatN : 0;
        state = Run;
        lastAt = t;
        if (std::abs(b2 - b1) > kDrift * limit) {
            // the scene changed during the check: no verdict, again later (twice as long each time)
            const double again = std::min(kRetryS * (double)(1 << std::min(putOff, 8)), kRetryMaxS);
            if (putOff++ < 3 && log)
                log("low latency: the check of the wait is put off for %.0f s, the frame time is changing (%.2f ms, %.2f ms "
                    "without the wait, %.2f ms)",
                    again, b1, a, b2);
            nextAt = t + again;
            retry = true;
            return true;
        }
        putOff = 0;
        waitThen = waited;
        frameLo = byFrame && frameHi > 0 ? std::min(frameLo, with) : with;
        frameHi = byFrame && frameHi > 0 ? std::max(frameHi, with) : with;
        if (waited < kNoWaitMs) {
            nextAt = t + kAgainS;
            return true;
        }
        const bool costs = cost > costLimit;
        const bool noGain = !costs && haveLat && latWithout - latWith < kGain * waited - kGainMs;
        if (!costs && !noGain) {
            if (log && (said < 4 || fails || kept == 0))
                log(haveLat ? "low latency: the wait (%.1f ms) is kept: frame %.2f ms with it, %.2f ms without; latency %.1f "
                              "ms with it, %.1f ms without"
                            : "low latency: the wait (%.1f ms) is kept: frame %.2f ms with it, %.2f ms without",
                    waited, with, a, latWith, latWithout);
            said++;
            fails = 0;
            doubt = false;
            ++kept;
            if (cutCost > 0) {
                // A cut by the cost is small (a millisecond or two), and kLongerMs is a good part of it: the wait
                // gets longer only at the regular checks (from the third time it is kept in a row), not at the
                // confirmation kAgainS after the cut, and a wait that was made longer is checked again after
                // kAgainS, by a check that does not make it longer once more.
                const bool was = longer;
                longer = shortMs > 0 && kept >= 3 && !was;
                if (longer)
                    shortMs = std::max(0.0, shortMs - kLongerMs);
                nextAt = t + (kept == 1 || longer ? kAgainS : kEveryS);
                return true;
            }
            if (kept >= 2)   // kept again at a later check: a shortened wait gets a little longer
                shortMs = std::max(0.0, shortMs - kLongerMs);
            nextAt = t + (kept == 1 ? kAgainS : kEveryS);
            return true;
        }
        if (!doubt) {
            // not on one check's word: once more, as soon as the frame time is steady again
            doubt = true;
            if (log) {
                if (costs)
                    log("low latency: the wait (%.1f ms) may cost frame time: frame %.2f ms with it, %.2f ms without; checked once "
                        "more",
                        waited, with, a);
                else
                    log("low latency: the wait (%.1f ms) may not lower the latency: %.1f ms with it, %.1f ms without; checked "
                        "once more",
                        waited, latWith, latWithout);
            }
            nextAt = t;
            return true;
        }
        doubt = false;
        kept = 0;
        longer = false;
        // by the wait's length, as if the cost grew with it; or (the caller's choice) by the cost that was measured
        double less = std::max(kLessMs, waited * (1.0 - costLimit / std::max(cost, 1e-6)));
        if (cutCost > 0) {
            less = std::max(kLessMs, cutCost * cost);
            if (cutMaxMs > 0)
                less = std::min(less, cutMaxMs);
        }
        if (cutSumMs > 0)
            less = std::min(less, cutSumMs - shortMs);   // what is left under the ceiling for all cuts
        if (costs && less >= kCutLeftMs && waited - less >= kMinMs) {
            shortMs += less;
            if (log)
                log("low latency: the wait (%.1f ms) costs frame time: frame %.2f ms with it, %.2f ms without; it is %.1f ms "
                    "shorter from here on",
                    waited, with, a, shortMs);
            nextAt = t;   // the shorter wait is checked at once
            return true;
        }
        const double off = std::min(kOffS * (double)(1 << std::min(fails, 8)), kOffMaxS);
        if (log && fails < 3) {
            if (costs)
                log("low latency: the wait (%.1f ms) costs frame time: frame %.2f ms with it, %.2f ms without; no wait for "
                    "%.0f s",
                    waited, with, a, off);
            else
                log("low latency: the wait (%.1f ms) does not lower the latency: %.1f ms with it, %.1f ms without (frame "
                    "%.2f ms with it, %.2f ms without); no wait for %.0f s",
                    waited, latWith, latWithout, with, a, off);
        }
        fails++;
        shortMs = 0;
        state = Off;
        nextAt = t + off;
        return false;
    }

    // The direct reading decides (the top of this file)
    bool FrameDirect(double t, double dtMs, double waitedMs, bool steady, LogFn log)
    {
        if (!(dtMs > 0 && dtMs < 250) || !steady) {
            // a pause, a loading screen, a hitch: the window under way says nothing about the frames after it, and the
            // pacer settles again (kFirstS, as the A/B check waits)
            frameMs = 0;
            win = Win();
            doubt = false;
            holdUntil = std::max(holdUntil, t + kFirstS);
            return state != Off || t >= nextAt;
        }
        frameMs = frameMs > 0 ? frameMs + (dtMs - frameMs) * 0.1 : dtMs;
        waitSlow += (waitedMs - waitSlow) * 0.05;
        if (state != Run) {   // Off (an A/B state does not come here)
            if (t < nextAt)
                return false;
            state = Run;
            Changed();
            holdUntil = t + kFirstS;   // the wait is back: judged when it has settled
            return true;
        }
        if (shortMs > 0 && waitSlow < kNoWaitMs) {
            // shortened until nothing is left: no frame shows room for more, a little longer again every kRegimeS seconds
            if (idleSince < 0)
                idleSince = t;
            else if (t - idleSince > kRegimeS) {
                shortMs = std::max(0.0, shortMs - kLongerMs);
                idleSince = t;
                Changed();
            }
        } else {
            idleSince = -1;
        }
        if (win.from >= 0)
            win.Dt(dtMs);
        // a window closes after kDirectS with enough frames for a verdict; at a low frame rate it goes on (kDirectMaxS)
        if (win.from < 0 || t - win.from < kDirectS || (!win.Enough(directMid) && t - win.from < kDirectMaxS))
            return true;
        const bool may = DirectVerdict(t, true, log);
        if (win.from >= 0)
            win = Win();
        return may;
    }

    // The squared standard error of a window's mean of n figures without the largest (sum, sum of squares, largest)
    static double SeSq(double sum, double sq, double most, int n)
    {
        const int k = n - 1;   // the figures the mean is of
        if (k < 2)
            return 0;
        const double s = sum - most, q = sq - most * most;
        return std::max(0.0, (q - s * s / k) / (k - 1)) / k;
    }

    // The direct reading's verdict on the window (now = true: the window under way; false: =ab's readings during the
    // A/B check's windows with the wait), and its line. With direct = 1 it decides; with 2 it only says what it would do.
    bool DirectVerdict(double t, bool now, LogFn log)
    {
        Win& w = now ? win : abWin;
        const bool acts = direct == 1 && now;
        const int n = w.why[Direct::Counted];
        // The means leave out the one frame that idled most: a single frame whose work came short (a hitch; under
        // AutoPace.h's GPU side one sampled frame in a hundred or two, 2 - 6 ms) is no cost of the wait, and with
        // some six sampled frames a window it would count as 0.5 ms or more a frame. The idle between the
        // submissions is that of the window's sampled frames: they stand for the frames between them.
        const double mid = w.nMid >= kDirectMid ? (w.mid - w.midMax) / (w.nMid - 1) : -1;
        const double before = n >= 2 ? (w.cost - w.costMax) / (n - 1) : 0;
        const double wait = n ? w.wait / n : 0, cost = before + std::max(0.0, mid);
        const double gain = wait - cost, room = w.RoomLow();
        const double limit = std::max(kCostMs, kCost * frameMs);
        // the noise of the cost: the standard error of the mean before the work (the top of this file). Not of the idle
        // between the submissions: three to six sampled frames a window make that error as large as the costs to find
        // (a simulated idle of about 1 ms in the middle of every frame: 0.3 - 1.4 ms), and two windows in a row of
        // their own samples, each without its largest, guard it as before
        const double noise = std::sqrt(SeSq(w.cost, w.costSq, w.costMax, n));
        // the scene has to be steady, as for the A/B check: the frame time of the window's two halves, and of the window
        // and the window before, within kSteady x the limit of each other (the end of a cutscene: the wait it had is too
        // long for the play after it for a second or two, until the pacer has followed), or within kSteadyNoise
        // standard errors of their difference (the frames' own spread)
        bool changing = false, moving = false;
        double f = 0, dHalves = 0, dBefore = 0, seHalves = 0, seBefore = 0;
        if (now) {
            double h0, h1, se;
            w.Frames(f, h0, h1, se, seHalves);
            dHalves = h1 - h0;
            dBefore = winFrame > 0 ? f - winFrame : 0;
            seBefore = std::sqrt(se * se + winSe * winSe);
            const auto apart = [&](double d, double s) {
                return std::abs(d) > kSteady * limit && std::abs(d) > kSteadyNoise * s;
            };
            changing = f <= 0 || winFrame <= 0 || apart(dBefore, seBefore) || apart(dHalves, seHalves);
            winFrame = f;
            winSe = se;
            // the wait moves (the top of this file): no verdict now, nor kFirstS after it
            const double level = w.nAll ? w.waitAll / w.nAll : 0;
            moving = winWait > 0 && level > 0 && std::abs(level - winWait) > std::max(kMoveMs, kMove * winWait);
            if (level > 0)
                winWait = winWait > 0 ? winWait + 0.2 * (level - winWait) : level;
            if (moving)
                holdUntil = std::max(holdUntil, t + kFirstS);
        }
        const bool settling = now && t < holdUntil, display = w.Display(displayStood), most = w.Most();
        const bool enough =
            w.Enough(directMid) && wait >= kNoWaitMs && !settling && !display && most && !changing && !moving;
        const bool costs = enough && cost > limit + kCostNoise * noise;
        const bool noGain = enough && !costs && gain < kGain * wait - kGainMs;
        // what it does: kept, a cut that grows back, a first doubt, a cut, off
        const char* what = moving ? "no verdict, the wait is moving" : settling ? "no verdict yet, the pacer settles"
                           : display ? "no verdict, the display paces the frames"
                           : !w.Enough(directMid) || wait < kNoWaitMs ? "no verdict"
                           : !most ? "no verdict, most frames are left out"
                           : changing ? "no verdict, the frame time is changing" : costs ? "costs" : noGain ? "no gain" : "kept";
        double off = 0, less = 0;
        bool may = true, grow = false;
        if (acts && doubt && t - doubtAt > kDoubtS)
            doubt = false;   // the window that had the doubt is long ago
        if (enough && !costs && !noGain) {
            roomRun = shortMs > 0 && cost <= limit / 2 && room >= kLongerMs + kRoomMs ? roomRun + 1 : 0;
            grow = roomRun >= kRoomWindows;
            if (acts) {
                if (log && (kept == 0 || fails))
                    log("low latency: the wait (%.1f ms) is kept (direct): the GPU idles %.2f ms a frame for it, %d of %d frames "
                        "counted; it takes %.1f ms of queue time",
                        wait, cost, n, w.frames, gain);
                if (kept == 0)
                    ++kept;
                fails = 0;
                doubt = false;
                if (grow) {
                    roomRun = 0;
                    shortMs = std::max(0.0, shortMs - kLongerMs);
                    lastAt = t;
                    what = "kept, longer again";
                    if (log)
                        log("low latency: the wait gets %.1f ms longer again, the cut is %.1f ms now (direct: its frames' work "
                            "stood %.1f ms in the GPU's queue at the least)",
                            kLongerMs, shortMs, room);
                    Changed();
                }
            }
        } else if (enough) {
            roomRun = 0;
            if (!acts) {
                what = costs ? "costs" : "no gain";
            } else if (!doubt) {
                doubt = true;
                doubtAt = t;
                what = costs ? "may cost" : "may not lower the latency";
                if (log)
                    log(costs ? "low latency: the wait (%.1f ms) may cost frame time (direct): the GPU idles %.2f ms a frame for "
                                "it, %d frames; checked once more"
                              : "low latency: the wait (%.1f ms) may not lower the latency (direct): the GPU idles %.2f ms a "
                                "frame for it, %d frames; checked once more",
                        wait, cost, n);
            } else {
                doubt = false;
                kept = 0;
                lastAt = t;
                // by the cost (the GPU's idle that the wait made), as the caller's cutCost does, with its ceilings
                less = std::max(kLessMs, (cutCost > 0 ? cutCost : kDirectCut) * cost);
                if (cutMaxMs > 0)
                    less = std::min(less, cutMaxMs);
                if (cutSumMs > 0)
                    less = std::min(less, cutSumMs - shortMs);
                if (costs && less >= kCutLeftMs && wait - less >= kMinMs) {
                    shortMs += less;
                    what = "costs, cut";
                    if (log)
                        log("low latency: the wait (%.1f ms) costs frame time (direct): the GPU idles %.2f ms a frame for it, "
                            "%d frames; it is %.1f ms shorter from here on",
                            wait, cost, n, shortMs);
                } else {
                    off = std::min(kOffS * (double)(1 << std::min(fails, 8)), kOffMaxS);
                    what = costs ? "costs, off" : "no gain, off";
                    if (log && fails < 3)
                        log(costs ? "low latency: the wait (%.1f ms) costs frame time (direct): the GPU idles %.2f ms a frame "
                                    "for it, %d frames; no wait for %.0f s"
                                  : "low latency: the wait (%.1f ms) does not lower the latency (direct): the GPU idles %.2f "
                                    "ms a frame for it, %d frames; no wait for %.0f s",
                            wait, cost, n, off);
                    fails++;
                    shortMs = 0;
                    state = Off;
                    nextAt = t + off;
                    may = false;
                }
                Changed();
            }
        }
        // the window's line: one each window; after the first 200, every tenth and those that change the wait. The
        // noise figures are those the verdict weighed (standard errors from the window's own frames)
        if (log && w.frames && (saidWin < 200 || saidWin % 10 == 0 || !now || (acts && (costs || noGain || grow)))) {
            char in[48], fr[160] = "";
            if (mid >= 0)
                snprintf(in, sizeof in, "%.2f (%d sampled)", mid, w.nMid);
            else
                snprintf(in, sizeof in, "%s", directMid ? "not known yet" : "not sampled");
            if (now)
                snprintf(fr, sizeof fr, "; frame %.2f ms, halves %+.2f (noise %.2f), the window before %+.2f (noise %.2f)", f, dHalves,
                         seHalves, dBefore, seBefore);
            log("low latency: direct%s, %.1f s: wait %.2f ms, GPU idle for it %.2f ms (before the work %.2f, inside it %s), "
                "noise %.2f ms, gain %.2f ms, room %.1f ms; %d frames: %d counted, %d no wait, %d cap, %d cpu, %d paced, %d no data%s "
                "-> %s%s",
                acts ? "" : now ? " (ab)" : " (ab) next to this verdict", now ? t - w.from : 0.0, wait, cost, before, in, noise,
                gain, room > -1e8 ? room : 0.0, w.frames, n, w.why[Direct::NoWait], w.why[Direct::Cap], w.why[Direct::Cpu],
                w.why[Direct::Paced], w.why[Direct::NoData], fr, !acts && enough ? "would be " : "", what);
        }
        if (log && w.frames)
            saidWin++;
        if (!now)
            w = Win();
        return may;
    }
};

// The FSR routes' reading of a frame (ffxfg/ffx_xefg_lowlat.cpp, LatHold): the hold before the frame (waitMs); when the
// frame's first work reached the game's queue after the GPU was through with the frame before (gapMs; negative: before,
// it stood in the queue); how long the frame was held up in front of its Present (blockMs; heldUpMs and more: it was).
// No render thread is seen there: the hold put the frame's work off by all of it. A frame whose work reached an idle
// GPU by more than the hold came late by itself (Cpu); one that was held up in front of its Present all the same
// waited for a release that was not the GPU's (Paced: XeSS-FG's presentation thread, the display).
inline Direct FromHold(double waitMs, double gapMs, double blockMs, double heldUpMs)
{
    Direct d;
    d.waitMs = waitMs;
    if (waitMs < Check::kNoWaitMs) {
        d.why = Direct::NoWait;
        return d;
    }
    const Piece p = {gapMs, 0};
    d = Attribute(waitMs, waitMs, &p, 1, 0, nullptr, 0);
    if (gapMs > 0 && blockMs >= heldUpMs) {
        d.why = Direct::Paced;
        d.stood = true;
    } else if (d.why == Direct::Paced) {
        d.why = Direct::Cpu;
    }
    return d;
}
}   // namespace lowlat
