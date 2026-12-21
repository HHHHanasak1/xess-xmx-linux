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
// when the frame time has moved by 5 % beyond those the checks since the last scheduled one saw.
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
//
// The GPU's side (gpuMoreMs; kGpu*; IGDEXT_XELL_GPU, off unless set). The reports end where Present returns, and the
// wait above lines a frame up with the render thread and with XeSS-FG's hold of Present. Neither says when the GPU
// gets to the frame's work. A render thread can be a good part of a frame ahead of the GPU: Wuthering Waves at 4x
// on an Arc B390 (2026-12-16) hands a frame's first work to its queue 13.6 ms before the GPU has finished the frame
// before, and XeSS-FG's work of a frame (submitted inside Present) is there 19.6 ms before the GPU has finished the
// game's own; the GPU finishes a frame 23 ms after its Present returned. That time is in the latency, behind the
// stamp the reports end with.
// GpuSide.cpp gives the newest frames as the game's queue saw them: the first submission after the Present before,
// the call and the return of Present, XeSS-FG's first submission inside it, and when the GPU had finished the
// game's own work and the frame (GpuStamps). A Present belongs to the report whose present end follows its return
// within 1 ms. From the matched frames:
//   - what a frame needs from its simulation start until its first work is at the queue, and until XeSS-FG's work is
//     (the ninth of ten: a frame that needs longer than most is late anyway);
//   - the GPU's time for the game's own work of a frame (the tenth lowest of ten), and its period;
//   - when the GPU will have finished the frame before this one: the newest frame it has finished + its period for
//     each frame since.
// The frame then starts no sooner than: that moment - kGpuKeepMs - what it needs to its first work, and no sooner
// than: that moment + the GPU's time for its own work - kGpuKeepMs - what it needs to XeSS-FG's work. Its first
// work reaches the queue kGpuKeepMs before the GPU is free for it, and XeSS-FG's work before the GPU is through with
// the rest. The same holds for every submission in between: a game that hands a frame's work over piece by piece
// (Wuthering Waves: 16 ms from the first submission to Present) must have each piece at the queue before the GPU
// has finished the pieces before it, or the GPU waits in the middle of the frame (with the two ends alone that game
// lost 2.5 to 3 % of its frame rate). GpuSide.cpp samples one frame in eight with a stamp for every submission:
// when it was made and when the GPU had finished it. From those, each submission's time after the simulation start
// less the GPU's work on the frame before it; the largest of a sampled frame is what that frame asks for, and the
// largest of the last kGpuMid sampled frames counts (gpuMidMs).
// It is a "not before" next to the wait above, taken when it is the later one, and it is counted from
// the GPU's clock: a frame that starts later for it comes later to its Present, the Present returns later, and a
// start counted from there would be later again, frame after frame (a first version, a fixed time added to the
// wait, did that: 33.3 instead of 30.9 ms a frame in that game). A frame whose work reaches an idle GPU gets no
// later start from it: there the GPU's clock is behind the render thread's.
// The moment the GPU gets free is predicted a few frames ahead, and is off by a millisecond or two. So the later
// start is never more than the newest finished frames really had to give: what the GPU's side measured of each (the
// lesser of its two times) + what it was started later for the rule, the lower quarter of them, less what the rule
// keeps (gpuCapMs). A frame whose work reaches an idle GPU has nothing to give, and gets no later start at all,
// whatever the prediction says.
// Frames that still came short (less than kGpuShortMs in the queue) make the rule keep kGpuAdaptUpMs more each,
// kGpuAdaptMaxMs at most, and the others take that back slowly (gpuAdaptMs). A sampled frame says that of every
// submission: the time the one stood in the queue that the GPU got to soonest (the log's "stood ... ms in the queue
// at the least": what is left to take); one that came short there makes the rule keep kGpuAdaptMidMs more, as it
// stands for the frames between the samples. A margin (IGDEXT_XELL_CAP=auto:<ms>)
// and the check's cut ask for that much more in the queue. The later start is never more than kGpuMaxShare of the
// frame time and is part of the wait the check tests; the latency the check judges by then runs to where the GPU
// has finished the frame (XeLL's figure + the time from the end of Present to there, gpuAfterMs): what the rule
// takes away is behind Present.
// What a frame needs is taken from the reports only while they are of frames with the wait (as the CPU term is):
// a frame without the wait has the queue in front of the render thread in those times. After frames without the
// wait (the check's window) the rule goes on at once with the needs it knew before them, and with the GPU's clock
// as it is now, so that the check's two windows with the wait have the same rule in them.
// A verdict of the check against a wait that had the rule's later start in it (kGpuActiveMs and more, smoothed) goes
// to the rule first: what the GPU's side cannot see (work of another queue that a frame's work waits for, a
// prediction that is off) must not cost the wait it sits on. The rule gives no later start for kGpuOffS seconds
// (twice as long each time, kGpuOffMaxS at most; the short time again once a wait with the rule in it was kept),
// the check is as it was before that verdict, and the wait without the rule is checked at once. When the rule is
// in the waits again it is checked kFirstS later, and that one check decides. The check needs a steady frame time
// for a verdict; while a scene changes the rule stays. (A test of the rule's own, the 100 frames after it came on
// against the 100 before, took a scene that got heavier by itself for a cost on the device, and is gone.)
// With IGDEXT_XELL_GPU=log the GPU's side is measured and logged and every wait is as without it.
//
// The check's direct reading (DirectFrames; common/lowlat_check.h, "The direct reading"). Wherever the GPU's side is
// watched (IGDEXT_XELL_GPU=1 or log; not with IGDEXT_XEFG_ASYNC, whose Presents GpuSide.cpp does not see), the check
// no longer takes the wait away: every frame the GPU has finished says what its wait cost. The frame of a report is
// the GPU side's Present whose return the report's present end follows within 1 ms (as above), and the frame before it
// is the Present before that one, if it is the report of the frame before. Its wait is the one this file made for it
// (ring: Slept's, less what the display's rate added to it). Its work is put off by the wait only as far as the render
// thread waited for the frame: render submit start - the present end of the frame before (late). A frame that came
// later than that by more than its wait (kIdleMs) came late by itself, by the game thread's own time or its own frame
// limit (Cpu). A frame that XeLL's own sleep held back kXellHeldMs or longer while XeLL has an interval (a frame cap
// of the game's, minimumIntervalUs; the caller tells xellHeldMs and xellInterval), and one the display's rate held
// back, are capped (Cap). A frame whose Present stood (kStandMs over inPresentFloor) while the GPU waited for its work
// waited for a release that was not the GPU's, the display's or a frame limit's (Paced): under FIFO or SteamOS's frame
// limit the time inside Present (lateMs) starts the frames later by what their Present would stand, and the GPU's idle
// in them is the display's. The pieces are the game's work (its first submission -> the GPU had finished it, doneR)
// and XeSS-FG's (its first submission inside Present -> doneD), and, in a sampled frame, every submission with when
// the GPU had finished it: so a sampled frame also says what the wait cost between the submissions (midMs), and the
// check counts that for the frames between the samples. The frames' reports and stamps are those of the GPU's side
// above (32 Presents); a frame is read once, a few frames after it started, when the GPU has finished it.
// GpuSide.cpp hands over the newest Present also while it is under way (GpuFrames leaves it out). Until 2026-12-18 it
// handed over none then: where xellSleep comes while the render thread is in Present (Death Stranding 2 at 4x on an
// Arc B390, 2026-12-18: a frame of 41 ms calls Present some 31 ms after its simulation started, the Present stands 14
// ms and more, and the next frame's xellSleep comes about 37 ms after that start), the direct reading and the rule
// above got stamps now and then only, and the direct reading began 115 s after frame generation came on, against
// 4.7 s at 3x, where the Present takes 2.5 - 4.9 ms (10 launches).
#pragma once
#include "../../../common/lowlat_check.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

// xellGetFramesReports: per-frame time stamps (ns) XeLL collects. A frame that is not finished has no prE yet.
#pragma pack(push, 8)
struct XellFrameReport { uint32_t id; uint64_t simS, simE, rsS, rsE, prS, prE, r1, r2, r3, r4, r5; };
#pragma pack(pop)

// One Present of the game as its queue saw it (GpuSide.cpp), ns on the clock of the reports, 0 = not there (yet):
// the game's first submission since the Present before returned, the call of this Present, XeSS-FG's first submission
// since, its return, and when the GPU had finished what was on the queue at the call (the game's own work of the
// frame) and at the return (XeSS-FG's too).
// A sampled frame also has its submissions to the queue, XeSS-FG's included: when each was made (subT) and when the
// GPU had finished it (subDone). nall: how many it made; with more than kSubs the last stamp stands for all from
// there on (made when the first of them was, finished when the last of them was).
struct GpuStamps
{
    enum { kSubs = 24 };
    uint64_t first, presS, fg, presE, doneR, doneD;
    uint32_t nsub, nall;
    uint64_t subT[kSubs], subDone[kSubs];
};

struct AutoPace
{
    static constexpr double kCutCost = 2.5, kCutMaxMs = 2.0, kCutSumMs = 3.0, kRegimeFrame = 0.05;
    static constexpr double kStartCpuMs = 10, kQueueMs = 4, kCpuFloorMs = 0.5;
    static constexpr int kStartFrames = 90, kQueueFrames = 30, kKnownFrames = 64;
    static constexpr double kLateKeepMs = 1.25, kLateGain = 0.02, kLateUpMs = 0.04, kLateDownMs = 0.25, kLateGoneMs = 0.3, kLateMaxShare = 0.3;
    static constexpr int kLateFrames = 32, kLateNow = 8, kLateGenFrames = 3;
    static constexpr double kCapOver = 1.004;
    static constexpr double kGpuKeepMs = 1.5, kGpuMaxShare = 0.6, kGpuShortMs = 0.3, kGpuAdaptUpMs = 0.25, kGpuAdaptDownMs = 0.005, kGpuAdaptMaxMs = 4.0;
    static constexpr double kGpuOffS = 60, kGpuOffMaxS = 600, kGpuActiveMs = 0.3, kGpuAdaptMidMs = 0.5;
    static constexpr double kXellHeldMs = 0.25, kCapHeldMs = 0.05;   // the direct reading: a frame a cap held back this long
    static constexpr double kStandMs = 0.5;   // ... a Present that took this much over its floor stood (DirectOf)
    static constexpr int kGpuFrames = 8;
    enum { kGpuRing = 32, kGpuMid = 8 };
    enum { kRing = 128 };

    // the caller's
    lowlat::Check chk;         // the check of the wait (IGDEXT_XELL_CHECK=0: chk.on = false)
    double marginMs = 0;       // IGDEXT_XELL_CAP=auto:<ms>: every frame starts this much earlier (later if negative)
    bool ownQueue = true;      // false: the CPU term as it was before 2026-12, the lowest value whatever the start
                               // (only the test sets it, to show what the rule above is for)
    bool late = true;          // IGDEXT_XELL_LATE=0: the time inside Present stays where it is (lateMs stays 0)
    double lateKeepMs = kLateKeepMs, lateShare = 0.2;   // what it keeps over the floor, and of which share of the reports' Presents
    int gpu = 0;               // IGDEXT_XELL_GPU: 1 a frame also starts no sooner than the GPU's side says, 2 it is only measured
    GpuStamps gpuF[kGpuRing] = {}; int gpuN = 0;   // the newest Presents of the GPU's side, oldest first (GpuFrames, before Wait)
    double gpuMoreMs = 0;      // how much later than by the wait above the frame of this call starts for it
    double gpuAdaptMs = 0;     // what the rule keeps in the queue over kGpuKeepMs
    double gpuNeedMs = 0, gpuPeriodMs = 0;         // what a frame needs before the GPU must be free, and the GPU's period (for the log)
    bool gpuNeedOk = false;    // gpuNeedMs is of frames with the wait: it holds through frames without it
    double gpuCapMs = 0;       // the most a frame may start later for the rule: what the newest finished frames had in the queue to give
    double gpuMoreSlow = 0;    // gpuMoreMs of the frames that waited, smoothed: the rule is in the waits while this is over kGpuActiveMs
    double gpuOffS = 0, gpuOffUntil = 0;   // a verdict against the wait took the rule's later start away: for how long, until when (s)
    bool gpuBack = false;      // ... and the rule has not been checked since
    int gpuKept = 0;           // the check's count of kept waits when the rule was last looked at
    double gpuMidMs[kGpuMid] = {}; uint64_t gpuMidAt[kGpuMid] = {}; int gpuMidN = 0;   // what the last sampled frames asked for, and their Presents
    double sumGpuTight = 0; int nGpuTight = 0;   // for the log: the least time a submission of the sampled frames stood in the queue
    double totGpuTight = 0; int totGpuTightN = 0;   // ... and of all sampled frames so far (never reset: for a caller's own stretches)
    uint32_t gpuSubs = 0;      // for the log: the submissions of the last sampled frame
    double gpuAfterMs = -1;    // the end of Present -> the GPU has finished the frame, smoothed (-1: not known)
    double sumGpuStart = 0, sumGpuEnd = 0, sumGpuFrame = 0, sumGpuAfter = 0, sumGpuTurn = 0, sumGpuLate = 0; int nGpu = 0;   // for the log
    int genFrames = 0;         // generated frames a rendered frame, as XeSS-FG last told the driver (0: not told)
    double capHz = 0;          // IGDEXT_XELL_HZ: no more images a second than this, genFrames + 1 a rendered frame (0: no such floor)
    double lastCapMs = 0, waitedCapMs = 0, sumCap = 0;   // what the floor added to the last wait, to the one before, and for the log
    double lateMs = 0;         // every frame starts this much later: what its Present would stand otherwise
    double inPresentLow = -1, inPresentMed = -1;   // of the reports' finished frames: the lower fifth and the median, ms; -1: not known
    double inPresentNow = -1;  // the median of the newest kLateNow
    double inPresentFloor = -1;   // what a Present takes when it does not stand: among the shortest, coming up slowly
    double sumLate = 0, sumInPresent = 0; int nInPresent = 0;   // for the log
    // the check's direct reading (the top of this file): XeLL's own sleep in the call under way (the caller's, before
    // Wait), whether XeLL has an interval to hold frames back for, and the newest frame read
    double xellHeldMs = 0; bool xellInterval = false;
    uint32_t directLast = 0;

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
    double lastLatMs = 0;      // the latency of the newest finished frame, in the call that first saw it (0 otherwise)
    // what each frame was started with: how much earlier than its CPU time before the render thread gets free
    // (the margin and the check's cuts, less what it came too late for), and the wait that was made
    // more: how much later than by the reports it started for the GPU's side; cap: what of the wait was the display's
    // rate; xell: how long XeLL's own sleep held it back under XeLL's interval (0: no interval)
    struct Started { uint32_t id; float early, wait, more, cap, xell; };
    Started ring[kRing] = {};

    AutoPace()
    {
        chk.cutCost = kCutCost; chk.cutMaxMs = kCutMaxMs; chk.cutSumMs = kCutSumMs; chk.regimeFrame = kRegimeFrame;
        chk.abCost = lowlat::Check::kAbCost;   // the check that takes the wait away, where it runs (lowlat_check.h)
        chk.directMid = true;   // GpuSide.cpp samples one frame in eight
    }

    void Forget(bool all)
    {
        uncappedMs = 0; gN = 0; since = 0; waitRun = 0; cpuBase = 1e9; queued = 0;
        lateMs = 0; inPresentLow = inPresentMed = inPresentNow = inPresentFloor = -1;
        gpuMoreMs = 0; gpuN = 0; gpuAfterMs = -1; gpuMidN = 0;
        gpuMoreSlow = 0;
        if (all) { gpuAdaptMs = 0; gpuOffS = gpuOffUntil = 0; gpuBack = false; gpuKept = 0; gpuNeedOk = false; }
        if (all) { cpuKept = 0; known = 0; knownOnce = false; directLast = 0; }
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

    // A frame the GPU has finished (GpuSide.cpp), each once and oldest first, before Wait: its first work reached the
    // queue startMs before the GPU had finished the frame before, XeSS-FG's work endMs before the GPU had finished
    // the game's own (negative: after); the others are for the log
    void Gpu(double startMs, double endMs, double frameMs, double afterMs, double turnMs)
    {
        gpuAfterMs = gpuAfterMs < 0 ? afterMs : gpuAfterMs + 0.2 * (afterMs - gpuAfterMs);
        // a frame of the rule that came short: the rule keeps more; the others take that back slowly
        if (gpu == 1 && gpuMoreMs > 0 && std::min(startMs, endMs) < kGpuShortMs) gpuAdaptMs = std::min(gpuAdaptMs + kGpuAdaptUpMs, kGpuAdaptMaxMs);
        else gpuAdaptMs = std::max(0.0, gpuAdaptMs - kGpuAdaptDownMs);
        sumGpuStart += startMs; sumGpuEnd += endMs; sumGpuFrame += frameMs; sumGpuAfter += afterMs; sumGpuTurn += turnMs; ++nGpu;
    }

    // The newest Presents of the GPU's side with their stamps, oldest first, before Wait. The newest can still be under
    // way (no presE yet, the top of this file): the frames before it are the ones there are
    void GpuFrames(const GpuStamps* f, int n)
    {
        while (n > 0 && !f[n - 1].presE) --n;
        gpuN = n < 0 ? 0 : n > kGpuRing ? (int) kGpuRing : n;
        for (int i = 0; i < gpuN; ++i) gpuF[i] = f[n - gpuN + i];
    }

    // From now (ms) to the earliest start the GPU's side allows the frame `frame` (the top of this file); a large
    // negative number when it has nothing to say. started: the reports are of frames with the wait
    double GpuLeft(const XellFrameReport* r, uint32_t frame, double g, bool started)
    {
        double ls[64], le[64], own[64], avail[64]; int n = 0, no = 0, na = 0;
        gpuCapMs = 0;
        uint64_t doneNew = 0, doneOld = 0; uint32_t idNew = 0, idOld = 0;
        for (int i = 0; i < 64; ++i)
        {
            if (!r[i].id || !r[i].prE || !r[i].simS || r[i].prE <= r[i].simS) continue;
            for (int j = 0; j < gpuN; ++j)
            {
                const GpuStamps& f = gpuF[j];
                if (!f.presE || r[i].prE < f.presE || r[i].prE - f.presE >= 1000000ull) continue;
                const uint64_t first = f.first ? f.first : f.presS, fg = f.fg ? f.fg : f.presS;
                const uint64_t prevDone = j > 0 ? gpuF[j - 1].doneD : 0;
                if (first > r[i].simS && fg > r[i].simS && fg - r[i].simS < 1000000000ull)
                {
                    ls[n] = (double) (first - r[i].simS) / 1e6; le[n] = (double) (fg - r[i].simS) / 1e6; ++n;
                }
                if (f.doneR && prevDone && f.doneR > std::max(first, prevDone)) own[no++] = (double) (f.doneR - std::max(first, prevDone)) / 1e6;
                if (f.doneR && prevDone)
                {
                    // what this frame had in the queue, and what it would have had without its later start
                    const Started& s = ring[r[i].id % kRing];
                    avail[na++] = std::min(((double) prevDone - (double) first) / 1e6, ((double) f.doneR - (double) fg) / 1e6) + (s.id == r[i].id ? s.more : 0.0f);
                }
                // a sampled frame the GPU has finished, once: what its submissions ask for
                if (started && f.nsub > 0 && prevDone && f.doneD)
                {
                    bool have = false, whole = true;
                    for (int k = 0; k < kGpuMid && k < gpuMidN; ++k) have |= gpuMidAt[k] == f.presE;
                    for (uint32_t k = 0; k < f.nsub; ++k) whole &= f.subDone[k] != 0;
                    if (!have && whole)
                    {
                        double before = 0, ask = 0;   // the GPU's work on this frame before a submission; the most a submission asks for
                        double tight = 1e9;           // the least time a submission stood in the queue before the GPU got to it
                        uint64_t prev = prevDone;
                        for (uint32_t k = 0; k < f.nsub; ++k)
                        {
                            tight = std::min(tight, ((double) prev - (double) f.subT[k]) / 1e6);
                            ask = std::max(ask, ((double) f.subT[k] - (double) r[i].simS) / 1e6 - before);   // (made before the simulation started: it asks for nothing)
                            const uint64_t from = std::max(f.subT[k], prev);
                            if (f.subDone[k] > from) before += (double) (f.subDone[k] - from) / 1e6;
                            prev = std::max(prev, f.subDone[k]);
                        }
                        const Started& st = ring[r[i].id % kRing];
                        gpuMidMs[gpuMidN % kGpuMid] = ask; gpuMidAt[gpuMidN % kGpuMid] = f.presE; ++gpuMidN;
                        gpuSubs = f.nall; sumGpuTight += tight; ++nGpuTight; totGpuTight += tight; ++totGpuTightN;
                        // a frame of the rule in which a submission came short: the rule keeps more
                        if (gpu == 1 && st.id == r[i].id && st.more > 0 && tight < kGpuShortMs) gpuAdaptMs = std::min(gpuAdaptMs + kGpuAdaptMidMs, kGpuAdaptMaxMs);
                    }
                }
                if (f.doneD)
                {
                    if (r[i].id > idNew) { idNew = r[i].id; doneNew = f.doneD; }
                    if (!idOld || r[i].id < idOld) { idOld = r[i].id; doneOld = f.doneD; }
                }
                break;
            }
        }
        if (na < 8 || idNew < idOld + 4 || doneNew <= doneOld || frame <= idNew || frame - idNew > 16) return -1e9;
        const double per = (double) (doneNew - doneOld) / 1e6 / (idNew - idOld);
        if (!(per > 0.5 * g && per < 2.0 * g)) return -1e9;   // not a steady run of frames
        if (started)
        {
            // no sampled frame yet: what the submissions in between ask for is not known
            if (n < 8 || no < 4 || gpuMidN < 2) { gpuNeedOk = false; return -1e9; }
            std::sort(ls, ls + n); std::sort(le, le + n); std::sort(own, own + no);
            gpuNeedMs = std::max(ls[n * 9 / 10], le[n * 9 / 10] - own[no / 10]);
            for (int k = 0; k < kGpuMid && k < gpuMidN; ++k) gpuNeedMs = std::max(gpuNeedMs, gpuMidMs[k]);
            gpuNeedOk = true;
        }
        else if (!gpuNeedOk) return -1e9;   // frames without the wait: the needs known before them, if any
        std::sort(avail, avail + na);
        const double keep = kGpuKeepMs + std::max(0.0, marginMs) + chk.shortMs + gpuAdaptMs;
        gpuCapMs = std::max(0.0, avail[na / 4] - keep);
        gpuPeriodMs = per;
        const double free = ((double) doneNew - (double) nowNs) / 1e6 + (frame - 1 - idNew) * per;   // the GPU has finished the frame before this one
        return free - gpuNeedMs - keep;
    }

    // The direct reading of one finished frame (the top of this file): its report n, the report of the frame before
    // (p; null: not there, or not the frame before), the GPU's side of its Present (f) and of the Present before (e)
    lowlat::Direct DirectOf(const XellFrameReport& n, const XellFrameReport* p, const GpuStamps& f, const GpuStamps& e) const
    {
        lowlat::Direct d;   // NoData
        const Started& s = ring[n.id % kRing];
        if (s.id != n.id) return d;   // not a frame this file started
        d.waitMs = std::max(0.0, (double) s.wait - (double) s.cap);
        if (d.waitMs < lowlat::Check::kNoWaitMs) { d.why = lowlat::Direct::NoWait; return d; }
        if (s.cap > kCapHeldMs || s.xell >= kXellHeldMs) { d.why = lowlat::Direct::Cap; return d; }
        if (!p || !n.rsS || !p->prE || !e.doneD || !f.doneR || !f.doneD) return d;
        // the render thread waited this long for the frame (negative: the frame waited for the render thread)
        const double late = ((double) n.rsS - (double) p->prE) / 1e6;
        if (late > d.waitMs + lowlat::kIdleMs) { d.why = lowlat::Direct::Cpu; return d; }
        const double delay = std::max(0.0, std::min(d.waitMs, late));
        // ms after the GPU was through with the frame before
        const auto ms = [&](uint64_t ns) { return ((double) ns - (double) e.doneD) / 1e6; };
        const double first = ms(f.first ? f.first : f.presS), fg = ms(f.fg ? f.fg : f.presS), own = ms(f.doneR), done = ms(f.doneD);
        const lowlat::Piece two[2] = { { first, own - std::max(first, 0.0) }, { fg, done - std::max(fg, own) } };
        bool whole = f.nsub > 0;
        for (uint32_t k = 0; k < f.nsub; ++k) whole &= f.subDone[k] != 0;
        if (!whole) d = lowlat::Attribute(d.waitMs, delay, two, 2, 0, nullptr, 0);
        else
        {
            // a sampled frame: every submission, from when it was made to when the GPU had finished it
            lowlat::Piece all[GpuStamps::kSubs];
            double prev = 0;
            for (uint32_t k = 0; k < f.nsub; ++k)
            {
                all[k].at = ms(f.subT[k]);
                all[k].busy = ms(f.subDone[k]) - std::max(all[k].at, prev);
                prev = std::max(prev, ms(f.subDone[k]));
            }
            d = lowlat::Attribute(d.waitMs, delay, all, (int) f.nsub, 0, two, 2);
        }
        // The frame's Present stood (kStandMs over what it takes when it does not stand: the frame was early for its
        // release) and yet the GPU waited for the frame's work: the frame was not late, its work was where the
        // release that its Present waited for let it be. Where the GPU waited before the frame's first work, that
        // release came after the GPU had been idle: not the GPU's but the display's or a frame limit's (FIFO, SteamOS's
        // limit; XeSS-FG's later images wait for the display). The time inside Present (lateMs) starts such frames
        // later on purpose, by what their Present would stand, and the GPU's idle in them (before the first work or,
        // with a light first piece, after it) is the display's: it would be there without the wait.
        if (d.why == lowlat::Direct::Counted && (d.costMs > 0 || d.midMs > 0) && inPresentFloor >= 0 && n.prS && n.prE > n.prS &&
            (double) (n.prE - n.prS) / 1e6 >= inPresentFloor + kStandMs)
        {
            d.why = lowlat::Direct::Paced;
            d.stood = true;
        }
        return d;
    }

    // Every frame the GPU has finished since the last call, once and oldest first, to the check (each call of Wait;
    // the reports and the GPU's side as they are now)
    void DirectFrames(const XellFrameReport* r, double tS)
    {
        for (int j = 1; j < gpuN; ++j)
        {
            const GpuStamps& f = gpuF[j];
            const GpuStamps& e = gpuF[j - 1];
            if (!f.doneD || !f.presE || !e.presE) continue;
            int a = -1, b = -1;
            for (int i = 0; i < 64; ++i)
            {
                if (!r[i].id || !r[i].prE) continue;
                if (r[i].prE >= f.presE && r[i].prE - f.presE < 1000000ull) a = i;
                else if (r[i].prE >= e.presE && r[i].prE - e.presE < 1000000ull) b = i;
            }
            if (a < 0) continue;
            if (r[a].id + 1000 < directLast) directLast = 0;   // XeLL's frame ids started over
            if (r[a].id <= directLast) continue;
            directLast = r[a].id;
            chk.Add(tS, DirectOf(r[a], b >= 0 && r[b].id + 1 == r[a].id ? &r[b] : nullptr, f, e));
        }
    }

    // The 64 reports as they are now, for the frame xellSleep was called with: the wait before its simulation may
    // start, in ms (0: none). Negative: nothing to say yet (the frame time is still being learned, a loading screen,
    // reports that do not fit); the caller then leaves out Slept and Done.
    double Wait(const XellFrameReport* r, uint32_t frame, lowlat::LogFn log)
    {
        uint32_t top = 0, low = 0xFFFFFFFFu; uint64_t topE = 0, topS = 0, lowE = 0; double cpuMin = 1e9;
        double early = 0;   // the most that a frame of these reports was started early on purpose
        cur = frame;
        lastLatMs = 0;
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
        lastLatMs = latMs;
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
                inPresentLow = b[std::min(nb - 1, (int) (nb * lateShare))]; inPresentMed = b[nb / 2]; inPresentNow = nn >= kLateNow / 2 ? now[nn / 2] : -1;
                const double low = b[nb / 16];
                inPresentFloor = inPresentFloor < 0 || low < inPresentFloor ? low : inPresentFloor + (low - inPresentFloor) * 0.002;
                sumInPresent += inPresentMed; ++nInPresent;
                if (late && genFrames >= kLateGenFrames && started && waitRun >= kStartFrames + kLateFrames)
                {
                    if (inPresentNow >= 0 && inPresentNow < inPresentFloor + kLateGoneMs) lateMs -= kLateDownMs;
                    else lateMs += std::max(-kLateDownMs, std::min(kLateUpMs, kLateGain * (inPresentLow - inPresentFloor - lateKeepMs)));
                    lateMs = std::max(0.0, std::min(lateMs, g * kLateMaxShare));
                }
            }
            else inPresentLow = inPresentMed = inPresentNow = -1;
            if (!late || genFrames < kLateGenFrames) lateMs = 0;
        }
        const double asked = ((double) topE - (double) nowNs) / 1e6 + q * g - cpuMs - marginMs - chk.shortMs + lateMs;
        const double leftCpu = held > 0 ? asked + held : asked;
        // The GPU's side (the top of this file): a second "not before", taken when it is the later one
        double leftMs = leftCpu;
        gpuMoreMs = 0;
        const double tS = (double) nowNs / 1e9;
        if (gpu && (started || gpuNeedOk) && gpuN >= kGpuFrames)
        {
            // (measured only, or taken away by the check for a while: the frames' needs are followed all the same)
            const double leftGpu = GpuLeft(r, frame, g, started);
            if (gpu == 1 && tS >= gpuOffUntil && leftGpu > std::max(leftCpu, 0.0))
            {
                gpuMoreMs = std::min({ leftGpu - std::max(leftCpu, 0.0), g * kGpuMaxShare, gpuCapMs });
                leftMs = std::max(leftCpu, 0.0) + gpuMoreMs;
                if (gpuMoreMs <= 0) leftMs = leftCpu;
            }
        }
        lastLeft = leftMs; lastG = g; lastQ = q; lastCpu = cpuMs;
        double sleepMs = leftMs < 0 ? 0 : leftMs > g * 2 ? g * 2 : leftMs;
        // the check: may this frame wait? (not asked during the very first start: the CPU time is a guess there)
        const double chkLatMs = latMs > 0 && gpu == 1 && gpuAfterMs >= 0 ? latMs + gpuAfterMs : latMs;
        if (gpu && chk.direct) DirectFrames(r, tS);   // the direct reading of the frames the GPU has finished since
        const bool gpuIn = gpu == 1 && gpuMoreSlow > kGpuActiveMs;   // the waits of late had the GPU's side in them
        if (gpuIn && gpuBack && chk.state == lowlat::Check::Run)
        {
            // back in the waits after a verdict took it away: checked as soon as the frames are steady, and one check decides
            chk.nextAt = chk.nextAt < 0 ? tS + lowlat::Check::kFirstS : std::min(chk.nextAt, tS + lowlat::Check::kFirstS);
            chk.doubt = true; chk.doubtAt = tS; gpuBack = false;
        }
        const lowlat::Check chkWas = gpuIn ? chk : lowlat::Check();
        bool mayWait = chk.Frame(tS, dtMs, waitedMs - waitedCapMs, chkLatMs, started || cpuKept > 0, log);
        if (gpuIn && (chk.shortMs > chkWas.shortMs + 1e-9 || (chk.state == lowlat::Check::Off && chkWas.state != lowlat::Check::Off)))
        {
            // a verdict against a wait with the GPU's side in it: that part goes first (the top of this file)
            chk = chkWas;
            chk.state = lowlat::Check::Run; chk.doubt = false; chk.lastAt = tS; chk.nextAt = tS;
            chk.Changed();   // the direct reading: the frames after this one are of the wait without the GPU's side
            gpuOffS = gpuOffS > 0 ? std::min(gpuOffS * 2, kGpuOffMaxS) : kGpuOffS;
            gpuOffUntil = tS + gpuOffS; gpuBack = true; gpuMoreSlow = 0;
            log("low latency: not so: that wait had the GPU's side in it (IGDEXT_XELL_GPU), and its later start goes first, for %.0f s; the wait "
                "without it stays as it was before this check and is checked now", gpuOffS);
            mayWait = true;
            gpuMoreMs = 0;
            sleepMs = leftCpu < 0 ? 0 : leftCpu > g * 2 ? g * 2 : leftCpu;
        }
        else if (gpu == 1 && chk.kept != gpuKept)
        {
            if (chk.kept > gpuKept && gpuIn) gpuOffS = 0;   // kept with the GPU's side in it: its next time off is the short one again
            gpuKept = chk.kept;
        }
        if (mayWait) ++waitRun;
        else { sleepMs = 0; waitRun = 0; queued = 0; gpuMoreMs = 0; }
        if (mayWait && gpu == 1) gpuMoreSlow += (gpuMoreMs - gpuMoreSlow) * 0.02;
        sumGpuLate += gpuMoreMs;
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
        s.id = frame; s.early = (float) std::max(0.0, leftCpu + aheadMs - sleepMs); s.wait = 0; s.more = (float) gpuMoreMs;
        s.cap = (float) lastCapMs; s.xell = xellInterval ? (float) xellHeldMs : 0.0f;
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
            if (gpu && nGpu)
            {
                log("low latency: the GPU's side (%d frames): a frame's first work %.1f ms %s, XeSS-FG's work %.1f ms %s; GPU %.1f ms a "
                    "frame, Present end -> GPU done %.1f ms, the game's own work done %.1f ms %s; the frames start %.1f ms later for it%s",
                    nGpu, std::abs(sumGpuStart / nGpu), sumGpuStart >= 0 ? "before the GPU got free" : "after the GPU got free",
                    std::abs(sumGpuEnd / nGpu), sumGpuEnd >= 0 ? "before the GPU had finished the game's own" : "after the GPU had finished the game's own",
                    sumGpuFrame / nGpu, sumGpuAfter / nGpu, std::abs(sumGpuTurn / nGpu), sumGpuTurn >= 0 ? "before Present returned" : "after Present returned",
                    sumGpuLate / nCalls, gpu == 1 ? "" : " (IGDEXT_XELL_GPU=log: only measured)");
                if (gpu == 1 && gpuPeriodMs > 0)
                    log("low latency: the GPU's side: a frame needs %.1f ms before the GPU must be free for it (%u submissions in the last sampled "
                        "frame), the GPU's period is %.2f ms, %.2f ms kept in the queue, %.1f ms later at most now%s", gpuNeedMs, gpuSubs, gpuPeriodMs,
                        kGpuKeepMs + std::max(0.0, marginMs) + chk.shortMs + gpuAdaptMs, gpuCapMs,
                        (double) nowNs / 1e9 < gpuOffUntil ? "; no later start now, the check took it away for a while" : "");
            }
            if (gpu && nGpuTight)
            {
                log("low latency: the GPU's side: the work of %d sampled frames stood %.1f ms in the queue at the least (the submission the GPU got to "
                    "soonest; negative: the GPU waited for it)", nGpuTight, sumGpuTight / nGpuTight);
                sumGpuTight = 0; nGpuTight = 0;
            }
            if (capHz > 0)
                log("low latency: no more than %.1f images a second (IGDEXT_XELL_HZ), %d a rendered frame: the frames started %.2f ms later for it",
                    capHz / kCapOver, genFrames + 1, sumCap / nCalls);
            nCalls = slept = nFrame = nLat = 0; sumSleep = sumSpin = sumFrame = sumLat = 0;
            sumLate = sumInPresent = sumCap = 0; nInPresent = 0;
            sumGpuStart = sumGpuEnd = sumGpuFrame = sumGpuAfter = sumGpuTurn = sumGpuLate = 0; nGpu = 0;
        }
    }
};
