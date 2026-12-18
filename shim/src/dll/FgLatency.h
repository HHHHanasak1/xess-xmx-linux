// FgLatency.h - vkd3d-proton's swap chain while XeSS frame generation presents on it: what holds the game back there
// for the display's sake, and the two variables of vkd3d-proton that change it, its images and its frame latency:
// which number, when, and whose variable it is. XefgHook.cpp uses it at libxess_fg.dll's two initialization calls;
// shim/test/fglat_test.cpp tests it. Header only; needs <windows.h>. All of it is in the namespace fglat.
//
// What vkd3d-proton does (libs/vkd3d/swapchain.c, v3.1-102).
//   * Present hands the frame to the thread that submits the D3D12 queue's work (dxgi_vk_swap_chain_present_callback).
//     There it takes an image of the Vulkan swap chain (vkAcquireNextImageKHR, without a timeout), copies the back
//     buffer into it and calls vkQueuePresentKHR. Whatever the game submits after that Present waits behind it on
//     the same thread. No Present is left out.
//   * Present then takes a slot of a semaphore that was made with (frame latency - 1) slots
//     (dxgi_vk_swap_chain_wait_internal_handle). A slot comes back when a Present is finished: the GPU has done its
//     copy or, in FIFO with VK_KHR_present_wait, its image has been shown (dxgi_vk_swap_chain_wait_worker). So when
//     a Present returns, no more than (frame latency - 1) Presents, itself included, are unfinished. The frame
//     latency is 3 (DEFAULT_FRAME_LATENCY) or VKD3D_SWAPCHAIN_LATENCY_FRAMES, 1 to 16, read once when the D3D12 swap
//     chain is created (dxgi_vk_swap_chain_init_sync_objects). The wait is left out only for NVIDIA's and AMD's low
//     latency, not for XeLL and not for this package's own.
//   * The Vulkan swap chain gets max(3, the surface's minimum) images, or what VKD3D_SWAPCHAIN_IMAGES says. It is
//     made on that submitting thread at the first Present and again after every change of the window, the format,
//     the colour space or the present mode (dxgi_vk_swap_chain_recreate_swapchain_in_present_task), and the variable
//     is read each time.
// What the display side does (gamescope, layer/VkLayer_FROG_gamescope_wsi.cpp and src/steamcompmgr.cpp). Its WSI layer
// gives 3 as the surface's minimum and always makes the driver's swap chain a mailbox. Of a window that presents
// without V-Sync the compositor keeps the image on screen, the one in the flip under way, the newest finished one,
// and every one whose copy the GPU has not finished; an older finished one goes back when a newer one is finished.
// With V-Sync, or with SteamOS's frame limiter on (the layer then offers vkd3d-proton FIFO only), it takes one
// image per refresh and vkd3d-proton counts a Present as finished when it has been shown.
//
// What that does to frame generation. At n x a rendered frame is n Presents, most of them made by XeSS-FG's
// presentation thread, and the game's next Present waits for that thread. The game is held back in two places:
//   * For the display. Where the Presents come faster than the display takes them, three images are not enough:
//     the submitting thread waits for an image, the Presents behind it stay unfinished, and the frame latency then
//     holds XeSS-FG's thread and the game behind it. The game renders about as fast as the display takes images
//     although the GPU could render more. (Images above the refresh rate are not shown either way.)
//   * For the GPU. No Present of a frame can be finished before the GPU has rendered that frame and its
//     interpolations. With a frame latency of 3 the first two return at once and the third waits until the GPU has
//     finished the first, which is the whole frame; XeSS-FG's thread is late from there, and the game behind it.
//     Without frame generation 3 lets a game run two frames ahead of the GPU; at 4x it is half a frame.
//
// Measured 2026-12-08: Wuthering Waves, XeSS SR and XeSS-FG 4x, Arc B390, SteamOS (gamescope, 1920x1200, 144 Hz),
// GE-Proton11-16, the shim's low latency on, no frame limiter, 150 to 174 Presents a second, the arms of a row at
// the same in-game time of day. "Latency" is the shim's figure, simulation start -> the game's Present has returned.
//   images, frame latency   by day                                   at night
//   3, 3 (default)          164.1 - 164.5 fps, 95.5 % of the         150.4 - 153.5 fps, latency 39 ms;
//                           render engine busy, latency 36 - 38 ms   vkAcquireNextImageKHR waits 540 - 690 ms of
//                                                                    every second
//   5, 3                    171.0 - 173.7 fps, latency 35 - 37 ms;   152.6 fps, 91.3 % busy, latency 37 - 39 ms;
//                           vkAcquireNextImageKHR waits 0.0 -        frame 26.22 ms with and without the low
//                           0.4 ms of every second                   latency's wait
//   3, 6                    168.3 - 172.5 fps, 97.2 - 97.5 % busy,   156.4 - 157.5 fps, latency 39 - 40 ms;
//                           latency 35.0 - 36.1 ms                   vkAcquireNextImageKHR waits 300 - 680 ms of
//                                                                    every second, as with 3
//   5, 6                    -                                        158.8 fps, 95.6 % busy, latency 38.5 - 41.6 ms
//                                                                    (every frame started 2 ms earlier)
//   5, 6, set by this shim  173.8 and 170.2 fps, latency             155.1 and 156.5 fps, latency 38 - 43 ms; the
//   (both automatic)        33 - 37 ms, the wait kept                check cut the wait by 1.5 and 2.0 ms and kept
//                                                                    it (154.4 fps in a run in which it did not cut)
//   3, 12                   no better than 3, 6
// So by day, where the display limited, the images gave all of the gain; at night, where the GPU did, the frame
// latency gave it and the images nothing. In every row the low latency's check kept its wait (at night with the
// larger frame latency once the wait started 2 ms earlier: AutoPace.h has that story). With 3 images and frame
// latency 6 an image was ready on the GPU 8.1 ms after its vkQueuePresentKHR call (median; 7.8 ms with 3), and at
// such a call no more than one earlier image was unfinished.
// From vkd3d-proton's own queue profile (VKD3D_QUEUE_PROFILE), by day: with 3 and 3, 54.5 % of the Present calls
// wait for a slot, 7.2 ms each (XeSS-FG's thread 568 ms of every second, the game's 65), and a Present then stands
// 7.5 ms in front of vkQueuePresentKHR (median). With 5 and 6 (and every frame started 2 ms earlier) no call
// waits and a Present stands 0.6 ms there. Its copy is finished 13.6 ms after the call in the one and 13.7 ms in
// the other: the wait moved from the image to the GPU, it did not grow.
//
// The two numbers, and what each costs.
//   * The images (ImagesFor: 5 = on screen + in the flip + newest finished + one unfinished copy + one to draw
//     into). Nobody waits for an image any more, and Present still waits for the GPU as before. The variable has
//     to stay set, because the Vulkan swap chain is made after the initialization call and made anew later; so
//     every swap chain the process creates from then on gets the images, also one without frame generation. In
//     FIFO that changes nothing (the frame latency of 3 stops the game at two unshown Presents before the images
//     run out). Without V-Sync and without a frame limiter such a swap chain is no longer held near the refresh
//     rate by the wait for an image: the game renders what the GPU can, and the newest finished image is shown.
//     Two images are 9 MB each at 1920x1200 (18 MB with a 16-bit format).
//   * The frame latency (FramesFor: the Presents of a rendered frame + 2, which is vkd3d-proton's own 3 without
//     frame generation): a frame's Presents and two more return without waiting for the GPU. With 3 images the
//     submitting thread still waits for an image, so up to (frame latency - 1) Presents, and the game's work
//     between them, can stand in front of vkQueuePresentKHR, where neither the shim's latency figure nor a
//     measurement at vkQueuePresentKHR sees them (by reading, with 3 images; with the default 5 a Present stood
//     0.6 ms there, above). In FIFO the frame latency could, by reading, be the length of the display's queue:
//     5 unshown Presents instead of 2 at 4x, up to 3 refresh intervals more. Measured 2026-12-15 with SteamOS's
//     frame limiter, which makes it FIFO: Cyberpunk 2077 at 4x, limit 144 on a 144 Hz VRR panel, 5 images, an
//     implicit layer above gamescope's WSI layer. With frame latency 6 no more than 2 Presents were unshown when
//     vkd3d-proton called vkQueuePresentKHR (2.00 on average; 1.78 with 3), and an image was shown 20.8 ms after
//     that call on average, against 18.7 ms with 3 (p50 20.6 against 20.1 ms): 2 ms, not 3 refresh intervals. The
//     game's Present waited 1 ms of every second with 6 and 721 ms with 3; with 6 the vkQueuePresentKHR calls came
//     one per refresh (7.0 ms apart, p50), with 3 in pairs (0.9 and 14.0 ms, p10 and p90); 141.4 against 141.1 fps.
//     And Present no longer waits for the GPU, which the low latency's wait used to lean on (measured; AutoPace.h).
// kAutomatic says which of the two the package does by itself: both. Either can be turned off, or given another
// number, with its switch.
// Not measured: 2x, 3x and more than 4x; a frame rate below the display's refresh rate; a swap chain that is
// initialized for 4x while the game's menu is at 2x; frame generation switched off on such a swap chain; the low
// latency off; the package's own frame generation DLL (ffxfg/); V-Sync in the game, and a frame limit below the
// refresh rate, with either number.
//
// How vkd3d-proton gets them. XeSS-FG creates the D3D12 swap chain inside xefgSwapChainD3D12InitFromSwapChainDesc,
// and inside xefgSwapChainD3D12InitFromSwapChain too, where it makes a new one in the place of the game's (Intel's
// xefg_swapchain_d3d12.h: "the swap chain was re-created"). vkd3d-proton reads both variables with
// GetEnvironmentVariableA, so setting them in this process is enough.
//   * The frame latency is read during that call: the variable holds the number for the length of the call and is
//     put back after it (Begin / End). A swap chain that the game creates at another time keeps vkd3d-proton's 3.
//   * The images are read later and again and again: the variable is set at the call and stays (KeepImages).
// Whose variables they are. SteamOS's Game Mode exports VKD3D_SWAPCHAIN_LATENCY_FRAMES=3 for every game
// (/usr/lib/steamos/gamescope-session), and a variable of the session cannot be told from one of the launch
// options: a 3, vkd3d-proton's own default, counts as not set, anything else is the user's and stays. Nothing
// exports VKD3D_SWAPCHAIN_IMAGES: one that is set and that this shim has not put there is the user's and stays.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace fglat
{
// The four names, each in this one place
constexpr const char* kLatencyVar = "VKD3D_SWAPCHAIN_LATENCY_FRAMES";
constexpr const char* kLatencySwitch = "IGDEXT_XEFG_LATENCY_FRAMES";     // auto, off or 0, 1 to 16
constexpr const char* kImagesVar = "VKD3D_SWAPCHAIN_IMAGES";
constexpr const char* kImagesSwitch = "IGDEXT_XEFG_SWAPCHAIN_IMAGES";    // auto, off or 0, 3 to 8

// What the package does by itself where XeSS-FG creates its swap chain: what the two switches mean while they are
// not set. THE ONE PLACE that says so.
//   AutoNothing   neither; IGDEXT_XEFG_SWAPCHAIN_IMAGES=auto and IGDEXT_XEFG_LATENCY_FRAMES=auto turn each on
//   AutoImages    the images, as IGDEXT_XEFG_SWAPCHAIN_IMAGES=auto
//   AutoLatency   the frame latency, as IGDEXT_XEFG_LATENCY_FRAMES=auto
//   AutoBoth      both; IGDEXT_XEFG_SWAPCHAIN_IMAGES=off and IGDEXT_XEFG_LATENCY_FRAMES=off turn each off
// AutoBoth since 2026-12-08: it is the set that was measured as the best by day and at night (the table at the top),
// and this shim was device-tested with both on. Under SteamOS's frame limiter (FIFO) the larger frame latency did
// not make the queue to the display longer (2026-12-15, the frame latency at the top): 2 ms more to the display at
// 4x, and the Presents more even. With V-Sync in the game it is not measured; by reading it can queue the Presents
// per rendered frame + 1 unshown in place of 2, which IGDEXT_XEFG_LATENCY_FRAMES=off takes away.
enum Automatic { AutoNothing, AutoImages, AutoLatency, AutoBoth };
const Automatic kAutomatic = AutoBoth;

const int kVkd3dLatency = 3;       // DEFAULT_FRAME_LATENCY
const int kVkd3dLatencyMax = 16;   // DXGI_MAX_SWAP_CHAIN_BUFFERS: the largest number vkd3d-proton takes
const int kExtra = 2;              // on top of the Presents of a rendered frame
const int kVkd3dImages = 3;        // what vkd3d-proton asks for by itself (where the surface does not want more)
const int kImages = 5;             // the top of this file has the count
const int kImagesMin = 3;          // what IGDEXT_XEFG_SWAPCHAIN_IMAGES takes. vkd3d-proton checks nothing and has room
const int kImagesMax = 8;          // for 16 images; more than 8 has no use

// The frame latency for a swap chain that gets `presents` Presents per rendered frame, and its images. The only
// place that says which numbers go with which multiplier. The images do not depend on it: what counts is whether
// the Presents come faster than the display takes them, and then finished images replace each other.
inline int FramesFor(int presents)
{
    return (std::max)(kVkd3dLatency, (std::min)(presents + kExtra, kVkd3dLatencyMax));
}
inline int ImagesFor(int /*presents*/)
{
    return kImages;
}

// A switch: IGDEXT_XEFG_LATENCY_FRAMES, IGDEXT_XEFG_SWAPCHAIN_IMAGES
enum Mode { Auto, Off, Fixed };
inline Mode UnsetLatency(Automatic a = kAutomatic) { return a == AutoLatency || a == AutoBoth ? Auto : Off; }
inline Mode UnsetImages(Automatic a = kAutomatic) { return a == AutoImages || a == AutoBoth ? Auto : Off; }
struct Switch
{
    Mode mode = Off;
    int number = 0;       // Fixed: the number
    bool given = false;   // the variable is set to one of its values
    bool bad = false;     // set to something else: ignored, as if it were not set
};
// `text`: nullptr or "" when the variable is not set; `unset`: what it means then; a number from lo to hi
inline Switch ParseSwitch(const char* text, Mode unset, int lo, int hi)
{
    Switch s;
    s.mode = unset;
    if (!text || !*text) return s;
    s.given = true;
    if (!_stricmp(text, "auto")) { s.mode = Auto; return s; }
    if (!_stricmp(text, "off") || !strcmp(text, "0")) { s.mode = Off; return s; }
    char* end = nullptr;
    const unsigned long v = text[0] >= '0' && text[0] <= '9' ? strtoul(text, &end, 10) : 0;
    if (end && *end == 0 && v >= (unsigned long) lo && v <= (unsigned long) hi) { s.mode = Fixed; s.number = (int) v; }
    else { s.given = false; s.bad = true; }
    return s;
}
inline Switch ParseLatency(const char* text, Automatic a = kAutomatic)
{
    return ParseSwitch(text, UnsetLatency(a), 1, kVkd3dLatencyMax);
}
inline Switch ParseImages(const char* text, Automatic a = kAutomatic)
{
    return ParseSwitch(text, UnsetImages(a), kImagesMin, kImagesMax);
}

// A variable's text; false when it is not set (an empty one counts as not set, as it does for vkd3d-proton). One
// that does not fit reads as "(too long)": the user's, never changed and so never put back from this copy.
constexpr const char* kTooLong = "(too long)";
inline bool ReadEnv(const char* name, char* text, size_t cap)
{
    const DWORD n = GetEnvironmentVariableA(name, text, (DWORD) cap);
    if (n == 0) { text[0] = 0; return false; }
    if (n >= cap) snprintf(text, cap, "%s", kTooLong);
    return true;
}
// A switch from the environment (one that does not fit is bad)
inline Switch ReadLatencySwitch(Automatic a = kAutomatic)
{
    char b[16];
    const DWORD n = GetEnvironmentVariableA(kLatencySwitch, b, sizeof(b));
    return ParseLatency(n >= sizeof(b) ? kTooLong : n ? b : nullptr, a);
}
inline Switch ReadImagesSwitch(Automatic a = kAutomatic)
{
    char b[16];
    const DWORD n = GetEnvironmentVariableA(kImagesSwitch, b, sizeof(b));
    return ParseImages(n >= sizeof(b) ? kTooLong : n ? b : nullptr, a);
}

// The Presents per rendered frame that XeSS-FG's swap chain is initialized for: 1 + the interpolated frames it can
// make at most; 0 = not known. XeSS-FG makes that maximum unless the game sets a lower number later
// (xefgSwapChainSetNumInterpolatedFrames cannot go above it), so the swap chain is sized for the largest multiplier
// it can show.
//   ask     the game's maxInterpolatedFrames (UINT32_MAX: the maximum supported)
//   sup     xefgSwapChainGetProperties' maxSupportedInterpolations before the initialization (0: not known)
//   xessFg  XESS_FG (0: not set). With it the override decides, not the game: Cyberpunk 2077 asks for 1 and is
//           initialized with 3 at XESS_FG=4, and XefgHook.cpp's Hook_XefgSetNum keeps a game's own number at it.
inline int PresentsPerFrame(uint32_t ask, uint32_t sup, int xessFg)
{
    if (sup < 1) return 0;
    uint32_t interp = sup;
    if (xessFg >= 2) interp = (std::min)(sup, (uint32_t) (std::min)(xessFg, 8) - 1);
    else if (ask >= 1 && ask < sup) interp = ask;
    return (int) (std::min)(interp, (uint32_t) kVkd3dLatencyMax) + 1;
}

// ---- the frame latency: VKD3D_SWAPCHAIN_LATENCY_FRAMES for the length of the initialization call ----

// What vkd3d-proton takes from the variable's text, as dxgi_vk_swap_chain_init_sync_objects reads it (a buffer of 8
// characters, strtoul with base 0, 1..16); 0: nothing, it keeps its default.
inline int Vkd3dReadsLatency(const char* text)
{
    if (!text || !*text || strlen(text) > 7) return 0;
    const unsigned long v = strtoul(text, nullptr, 0);
    return v >= 1 && v <= (unsigned long) kVkd3dLatencyMax ? (int) v : 0;
}

// What is known when XeSS-FG is about to create its swap chain
struct Inputs
{
    Switch sw;                // IGDEXT_XEFG_LATENCY_FRAMES
    bool varSet = false;      // VKD3D_SWAPCHAIN_LATENCY_FRAMES is in the environment ...
    int varFrames = 0;        // ... and what vkd3d-proton takes from it (Vkd3dReadsLatency)
    bool pacing = false;      // the shim's low latency is on (IGDEXT_XELL_CAP is auto)
    bool packageFg = false;   // the call comes from the package's own frame generation DLL (FSR routes, OFLOW_FG)
    uint32_t ask = 0, sup = 0;
    int xessFg = 0;
};
enum Why
{
    WhyAuto,        // set: the Presents per rendered frame + 2
    WhyFixed,       // set: the number of IGDEXT_XEFG_LATENCY_FRAMES
    WhyOff,         // not set: IGDEXT_XEFG_LATENCY_FRAMES is off, or not set where that means off
    WhyUser,        // not set: VKD3D_SWAPCHAIN_LATENCY_FRAMES holds something other than vkd3d-proton's default
    WhyPackageFg,   // not set: the package's own frame generation DLL initializes XeSS-FG
    WhyNoPacing,    // not set: the shim's low latency is off
    WhyUnknown,     // not set: XeSS-FG does not tell how many frames it can interpolate
    WhyDefault,     // not set: the number would be vkd3d-proton's default
};
struct Decision
{
    int frames;     // the number for VKD3D_SWAPCHAIN_LATENCY_FRAMES; 0: the variable stays as it is
    Why why;
    int presents;   // WhyAuto: the Presents per rendered frame it is made for
};

// The rules, in this order:
//   1. Off: nothing is set.
//   2. A VKD3D_SWAPCHAIN_LATENCY_FRAMES of the user's decides, whatever the package's switch says. One that vkd3d-proton
//      reads as 3 is not the user's (the top of this file).
//   3. IGDEXT_XEFG_LATENCY_FRAMES=<n>: that number, on every route and with or without the low latency.
//   4. Auto, for a game's own XeSS-FG while the shim's low latency is on, which is what was measured. Not for the
//      package's own frame generation DLL: its pacer takes the time a frame is held up in front of Present as its
//      input (ffxfg/ffx_xefg_lowlat.cpp), and that time is this very wait, so a larger number moves the point it
//      settles at; and not with the low latency off, where nothing holds the frames back but the swap chain.
inline Decision Decide(const Inputs& in)
{
    if (in.sw.mode == Off) return { 0, WhyOff, 0 };
    if (in.varSet && in.varFrames != kVkd3dLatency) return { 0, WhyUser, 0 };
    if (in.sw.mode == Fixed)
        return in.sw.number == kVkd3dLatency ? Decision{ 0, WhyDefault, 0 } : Decision{ in.sw.number, WhyFixed, 0 };
    if (in.packageFg) return { 0, WhyPackageFg, 0 };
    if (!in.pacing) return { 0, WhyNoPacing, 0 };
    const int presents = PresentsPerFrame(in.ask, in.sup, in.xessFg);
    if (presents < 1) return { 0, WhyUnknown, 0 };
    const int frames = FramesFor(presents);
    if (frames == kVkd3dLatency) return { 0, WhyDefault, presents };
    return { frames, WhyAuto, presents };
}

// The log's line for a decision; `varText` is the variable's text ("" when it is not set)
inline void Describe(const Inputs& in, const Decision& d, const char* varText, char* out, size_t cap)
{
    char was[96];
    if (in.varSet) snprintf(was, sizeof(was), "it was %s and is that again after the call", varText);
    else snprintf(was, sizeof(was), "it was not set and is taken away again after the call");
    switch (d.why)
    {
    case WhyAuto:
    {
        char how[96];
        if (in.xessFg >= 2) snprintf(how, sizeof(how), "XESS_FG=%d, XeSS-FG's maximum %u", in.xessFg, in.sup);
        else if (in.ask == UINT32_MAX) snprintf(how, sizeof(how), "the game asks for the maximum, XeSS-FG's is %u", in.sup);
        else snprintf(how, sizeof(how), "the game asks for %u, XeSS-FG's maximum %u", in.ask, in.sup);
        snprintf(out, cap, "swap chain latency: %s=%d for the swap chain XeSS-FG creates now: %d Presents per rendered frame + %d "
                 "(%d interpolated frames at most: %s); %s", kLatencyVar, d.frames, d.presents, kExtra, d.presents - 1, how, was);
        break;
    }
    case WhyFixed:
        snprintf(out, cap, "swap chain latency: %s=%d for the swap chain XeSS-FG creates now (%s=%d); %s", kLatencyVar, d.frames,
                 kLatencySwitch, in.sw.number, was);
        break;
    case WhyOff:
        if (in.sw.given) snprintf(out, cap, "swap chain latency: not changed (%s=off)", kLatencySwitch);
        else snprintf(out, cap, "swap chain latency: not changed (%s=auto or 1 to 16 sets a number)", kLatencySwitch);
        break;
    case WhyUser:
        snprintf(out, cap, "swap chain latency: not changed: %s=%s is set in the launch options or the environment and decides%s",
                 kLatencyVar, varText, in.varFrames ? "" : " (vkd3d-proton takes 1 to 16 and keeps its default 3 otherwise)");
        break;
    case WhyPackageFg:
        snprintf(out, cap, "swap chain latency: not changed: the package's own frame generation DLL initializes XeSS-FG (FSR routes, "
                 "OFLOW_FG), where a larger number is not measured; %s=<n> sets one", kLatencySwitch);
        break;
    case WhyNoPacing:
        snprintf(out, cap, "swap chain latency: not changed: the low latency is off (IGDEXT_XELL_CAP), and a larger number is "
                 "measured only with it; %s=<n> sets one", kLatencySwitch);
        break;
    case WhyUnknown:
        snprintf(out, cap, "swap chain latency: not changed: XeSS-FG does not tell how many frames it can interpolate; %s=<n> sets "
                 "a number", kLatencySwitch);
        break;
    default:
        snprintf(out, cap, "swap chain latency: not changed: %d is vkd3d-proton's default", kVkd3dLatency);
        break;
    }
}

// The variable around XeSS-FG's initialization calls. They can be nested: a game's plug-in that hooks the DXGI
// factory initializes a second context from inside the first one's call, on the same thread (LEGO Batman: Legacy of
// the Dark Knight). The outermost call decides, and the variable goes back when the last call has returned.
// Another thread that creates a swap chain between Begin and End would take the number too.
struct Bracket
{
    SRWLOCK lock = SRWLOCK_INIT;
    int depth = 0;      // initialization calls under way
    bool set = false;   // the variable holds our number ...
    bool had = false;   // ... and held `old` before
    char old[64] = {};
};
enum Began { BeganNothing, BeganSet, BeganInside, BeganFailed };

// Before the original call; frames 0: nothing to set
inline Began Begin(Bracket& b, int frames)
{
    Began r = BeganNothing;
    AcquireSRWLockExclusive(&b.lock);
    if (b.depth++ > 0) r = BeganInside;
    else if (frames > 0)
    {
        char num[8];
        snprintf(num, sizeof(num), "%d", frames);
        b.had = ReadEnv(kLatencyVar, b.old, sizeof(b.old));
        b.set = SetEnvironmentVariableA(kLatencyVar, num) != 0;
        r = b.set ? BeganSet : BeganFailed;
    }
    ReleaseSRWLockExclusive(&b.lock);
    return r;
}

// After it; false: the variable could not be put back
inline bool End(Bracket& b)
{
    bool ok = true;
    AcquireSRWLockExclusive(&b.lock);
    if (--b.depth == 0 && b.set)
    {
        ok = SetEnvironmentVariableA(kLatencyVar, b.had ? b.old : nullptr) != 0;
        b.set = false;
    }
    ReleaseSRWLockExclusive(&b.lock);
    return ok;
}

// ---- the images: VKD3D_SWAPCHAIN_IMAGES from the initialization call on ----

// What vkd3d-proton takes from the variable's text, as dxgi_vk_swap_chain_recreate_swapchain_in_present_task reads
// it (a buffer of 16 characters, used when it is not empty, strtoul with base 0, no range): -1: nothing, it asks
// for 3; otherwise the number, which only the surface's minimum and maximum bound.
inline int64_t Vkd3dReadsImages(const char* text)
{
    if (!text || !*text || strlen(text) > 15) return -1;
    return (int64_t) (uint32_t) strtoul(text, nullptr, 0);
}

struct ImagesInputs
{
    Switch sw;                // IGDEXT_XEFG_SWAPCHAIN_IMAGES
    bool varSet = false;      // VKD3D_SWAPCHAIN_IMAGES is in the environment ...
    int64_t varReads = -1;    // ... and what vkd3d-proton takes from it (Vkd3dReadsImages)
    int ours = 0;             // the number this shim put there at an earlier initialization; 0: none
    bool packageFg = false;   // as in Inputs
    int presents = 0;         // PresentsPerFrame; 0: not known
};
enum ImagesWhy
{
    ImgAuto,        // set: the images of ImagesFor
    ImgFixed,       // set: the number of IGDEXT_XEFG_SWAPCHAIN_IMAGES
    ImgAlready,     // nothing to do: the variable holds that number from an earlier initialization
    ImgOff,         // not set: IGDEXT_XEFG_SWAPCHAIN_IMAGES is off, or not set where that means off
    ImgUser,        // not set: VKD3D_SWAPCHAIN_IMAGES is the user's
    ImgPackageFg,   // not set: the package's own frame generation DLL initializes XeSS-FG
    ImgDefault,     // not set: the number is what vkd3d-proton asks for by itself
};
struct ImagesDecision
{
    int images;     // the number for VKD3D_SWAPCHAIN_IMAGES; 0: the variable stays as it is
    ImagesWhy why;
};

// The rules, in this order:
//   1. Off: nothing is set.
//   2. A VKD3D_SWAPCHAIN_IMAGES of the user's decides: one that is set and is not what this shim put there. Its text
//      is never changed, also where vkd3d-proton reads nothing from it.
//   3. IGDEXT_XEFG_SWAPCHAIN_IMAGES=<n>: that number, on every route.
//   4. Auto, for a game's own XeSS-FG, which is what was measured; with or without the low latency, which more
//      images do not touch (Present waits for the GPU as before). Not for the package's own frame generation DLL
//      (FSR routes, OFLOW_FG): not measured there.
// The same number once more (a second initialization, a nested one) changes nothing.
inline ImagesDecision DecideImages(const ImagesInputs& in)
{
    if (in.sw.mode == Off) return { 0, ImgOff };
    const bool mine = in.ours > 0 && in.varSet && in.varReads == in.ours;
    if (in.varSet && !mine) return { 0, ImgUser };
    int want = 0;
    ImagesWhy why = ImgAuto;
    if (in.sw.mode == Fixed) { want = in.sw.number; why = ImgFixed; }
    else if (in.packageFg) return { 0, ImgPackageFg };
    else want = ImagesFor(in.presents);
    if (mine && want == in.ours) return { 0, ImgAlready };
    if (!mine && want == kVkd3dImages) return { 0, ImgDefault };
    return { want, why };
}

// The log's line for a decision; `varText` is the variable's text ("" when it is not set)
inline void DescribeImages(const ImagesInputs& in, const ImagesDecision& d, const char* varText, char* out, size_t cap)
{
    switch (d.why)
    {
    case ImgAuto:
        snprintf(out, cap, "swap chain images: %s=%d from here on, for every swap chain this process creates (vkd3d-proton asks "
                 "for %d by itself; it reads the variable whenever it makes the Vulkan swap chain, first at the first Present)",
                 kImagesVar, d.images, kVkd3dImages);
        break;
    case ImgFixed:
        snprintf(out, cap, "swap chain images: %s=%d from here on, for every swap chain this process creates (%s=%d)", kImagesVar,
                 d.images, kImagesSwitch, in.sw.number);
        break;
    case ImgAlready:
        snprintf(out, cap, "swap chain images: %s=%d stays from an earlier initialization", kImagesVar, in.ours);
        break;
    case ImgOff:
        if (in.sw.given) snprintf(out, cap, "swap chain images: not changed (%s=off)", kImagesSwitch);
        else snprintf(out, cap, "swap chain images: not changed (%s=auto or %d to %d sets them)", kImagesSwitch, kImagesMin, kImagesMax);
        break;
    case ImgUser:
        snprintf(out, cap, "swap chain images: not changed: %s=%s is set in the launch options or the environment and decides%s",
                 kImagesVar, varText, in.varReads >= 0 ? "" : " (vkd3d-proton reads nothing from it and asks for 3)");
        break;
    case ImgPackageFg:
        snprintf(out, cap, "swap chain images: not changed: the package's own frame generation DLL initializes XeSS-FG (FSR routes, "
                 "OFLOW_FG), where more images are not measured; %s=<n> sets them", kImagesSwitch);
        break;
    default:
        snprintf(out, cap, "swap chain images: not changed: %d is what vkd3d-proton asks for by itself", kVkd3dImages);
        break;
    }
}

// What this shim has put into VKD3D_SWAPCHAIN_IMAGES
struct Kept
{
    SRWLOCK lock = SRWLOCK_INIT;
    int images = 0;
};

// At an initialization call, before the original: reads the variable, decides and, where a number comes out, puts it
// into the environment, where it stays. The caller fills in sw, packageFg and presents; the rest of `in` and
// `varText` (the variable's text before) are for DescribeImages. *failed: the variable could not be set.
inline ImagesDecision KeepImages(Kept& k, ImagesInputs& in, char* varText, size_t cap, bool* failed)
{
    AcquireSRWLockExclusive(&k.lock);
    in.varSet = ReadEnv(kImagesVar, varText, cap);
    in.varReads = in.varSet && strcmp(varText, kTooLong) ? Vkd3dReadsImages(varText) : -1;
    in.ours = k.images;
    const ImagesDecision d = DecideImages(in);
    *failed = false;
    if (d.images > 0)
    {
        char num[8];
        snprintf(num, sizeof(num), "%d", d.images);
        if (SetEnvironmentVariableA(kImagesVar, num)) k.images = d.images;
        else *failed = true;
    }
    ReleaseSRWLockExclusive(&k.lock);
    return d;
}
}
