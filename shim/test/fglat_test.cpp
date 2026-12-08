// fglat_test.cpp - tests shim/src/dll/FgLatency.h, the images and the frame latency of vkd3d-proton's swap chain
// under XeSS frame generation: the numbers, the two switches and what they mean while they are not set (for each
// value kAutomatic can have), the rules (who decides, and when nothing is set), the log's lines, and the two
// environment variables at an initialization call, read back the way vkd3d-proton's Windows build reads them.
// A console program without a GPU or a game; it runs on Windows and under Wine.
// Build and run: shim\test\build.bat (CI runs it in the job "shim"). Exit code 0: all checks passed.
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <string>
#include "../src/dll/FgLatency.h"

using namespace fglat;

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

// vkd3d_get_env_var of vkd3d-proton's Windows build (libs/vkd3d-common/platform.c), copied in what it does
static bool Vkd3dGetEnvVar(const char* name, char* value, size_t size)
{
    const DWORD len = GetEnvironmentVariableA(name, value, (DWORD) size);
    if (len > 0 && len <= size) return true;
    value[0] = '\0';
    return false;
}

// What vkd3d-proton takes from the environment at this moment for a swap chain's frame latency:
// dxgi_vk_swap_chain_init_sync_objects (libs/vkd3d/swapchain.c), copied in what it does: a buffer of 8, strtoul with
// base 0, 1..DXGI_MAX_SWAP_CHAIN_BUFFERS, else DEFAULT_FRAME_LATENCY.
static int Vkd3dTakes()
{
    char env[8];
    unsigned long latency = 3;
    if (Vkd3dGetEnvVar("VKD3D_SWAPCHAIN_LATENCY_FRAMES", env, sizeof(env)))
    {
        const unsigned long v = strtoul(env, nullptr, 0);
        if (v >= 1 && v <= 16) latency = v;
    }
    return (int) latency;
}

// ... and for the images of a Vulkan swap chain it makes at this moment, on a surface with that minimum and maximum
// (0: no maximum): dxgi_vk_swap_chain_recreate_swapchain_in_present_task, copied in what it does: max(3, minimum), a
// buffer of 16 whose result is not looked at, a text that is not empty, strtoul with base 0, max(minimum, n), the
// maximum.
static uint32_t Vkd3dTakesImages(uint32_t surfaceMin = 3, uint32_t surfaceMax = 0)
{
    char count_env[16];
    uint32_t count = (std::max)(3u, surfaceMin);
    Vkd3dGetEnvVar("VKD3D_SWAPCHAIN_IMAGES", count_env, sizeof(count_env));
    if (strlen(count_env) > 0)
    {
        const uint32_t override_image_count = (uint32_t) strtoul(count_env, nullptr, 0);
        count = (std::max)(surfaceMin, override_image_count);
    }
    if (surfaceMax && count > surfaceMax) count = surfaceMax;
    return count;
}

static void SetVar(const char* text) { SetEnvironmentVariableA(kLatencyVar, text); }   // nullptr: not set
static void SetImg(const char* text) { SetEnvironmentVariableA(kImagesVar, text); }
static std::string Get(const char* name)
{
    char b[128];
    const DWORD n = GetEnvironmentVariableA(name, b, sizeof(b));
    return n == 0 ? std::string("<not set>") : std::string(b, n);
}
static std::string Var() { return Get(kLatencyVar); }
static std::string Img() { return Get(kImagesVar); }

// The frame latency's part of one initialization call as XefgHook.cpp makes it (SwapChainBefore, the original call,
// SwapChainAfter). Returns what vkd3d-proton would take for a swap chain created inside the call; *why: the decision.
static int Call(const Switch& sw, bool pacing, bool packageFg, uint32_t ask, uint32_t sup, int xessFg, Bracket& b, Why* why = nullptr,
                std::string* line = nullptr)
{
    Inputs in;
    char var[64], text[640];
    in.sw = sw;
    in.varSet = ReadEnv(kLatencyVar, var, sizeof(var));
    in.varFrames = Vkd3dReadsLatency(var);
    in.pacing = pacing;
    in.packageFg = packageFg;
    in.ask = ask;
    in.sup = sup;
    in.xessFg = xessFg;
    const Decision d = Decide(in);
    Describe(in, d, var, text, sizeof(text));
    Begin(b, d.frames);
    const int inside = Vkd3dTakes();
    End(b);
    if (why) *why = d.why;
    if (line) *line = text;
    return inside;
}

// ... and the images' part. Returns what vkd3d-proton would take for a Vulkan swap chain made after the call.
static uint32_t CallImages(const Switch& sw, bool packageFg, int presents, Kept& k, ImagesWhy* why = nullptr, std::string* line = nullptr)
{
    ImagesInputs in;
    char var[64], text[640];
    bool failed = false;
    in.sw = sw;
    in.packageFg = packageFg;
    in.presents = presents;
    const ImagesDecision d = KeepImages(k, in, var, sizeof(var), &failed);
    DescribeImages(in, d, var, text, sizeof(text));
    Ok(!failed, "the variable could be set");
    if (why) *why = d.why;
    if (line) *line = text;
    return Vkd3dTakesImages();
}

static void TestNumber()
{
    // the measured point, and vkd3d-proton's own default for a swap chain without frame generation
    Ok(FramesFor(4) == 6, "4x: %d, measured with 6", FramesFor(4));
    Ok(FramesFor(1) == kVkd3dLatency, "one Present per rendered frame: %d, vkd3d-proton's default is %d", FramesFor(1), kVkd3dLatency);
    static const int want[] = { 3, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 16, 16 };   // 0 .. 16 Presents
    for (int p = 0; p <= 16; ++p) Ok(FramesFor(p) == want[p], "FramesFor(%d) = %d, want %d", p, FramesFor(p), want[p]);
    for (int p = -5; p <= 1000; ++p)
    {
        const int f = FramesFor(p);
        if (f < kVkd3dLatency || f > kVkd3dLatencyMax || (p > -5 && f < FramesFor(p - 1)))
        {
            Ok(false, "FramesFor(%d) = %d: below the default, above vkd3d-proton's maximum, or not monotonic", p, f);
            return;
        }
    }
    Ok(true, "");
    // the images: the measured 5 for every multiplier, more than vkd3d-proton's own, and a number the switch takes
    for (int p = 0; p <= 9; ++p) Ok(ImagesFor(p) == 5, "ImagesFor(%d) = %d, measured with 5", p, ImagesFor(p));
    Ok(kImages > kVkd3dImages && kImages >= kImagesMin && kImages <= kImagesMax && kImagesMax <= 16,
       "the images %d: above vkd3d-proton's %d, within %d to %d, and vkd3d-proton has room for 16", kImages, kVkd3dImages, kImagesMin, kImagesMax);
}

static void TestPresents()
{
    const uint32_t kMax = UINT32_MAX;
    static const struct { uint32_t ask, sup; int xessFg, want; const char* what; } t[] = {
        { 3, 3, 0, 4, "Wuthering Waves: asks for XeSS-FG's maximum 3" },
        { kMax, 3, 0, 4, "the maximum supported" },
        { 1, 3, 0, 2, "a game that asks for one interpolated frame" },
        { 1, 1, 0, 2, "Cyberpunk 2077 without an override" },
        { 1, 3, 4, 4, "Cyberpunk 2077 with XESS_FG=4: asks for 1, is initialized with 3" },
        { 4, 4, 5, 5, "Wuthering Waves with XESS_FG=5, the maximum raised to 4" },
        { 3, 3, 5, 4, "XESS_FG=5 where the maximum could not be raised" },
        { 3, 3, 2, 2, "XESS_FG=2 against a maximum of 3" },
        { 3, 3, 3, 3, "XESS_FG=3 against a maximum of 3" },
        { 7, 7, 8, 8, "XESS_FG=8" },
        { 7, 7, 16, 8, "XESS_FG=16 counts as 8" },
        { 0, 3, 0, 4, "a game that asks for 0: the maximum" },
        { 5, 3, 0, 4, "a game that asks for more than the maximum" },
        { 3, 1, 4, 2, "XESS_FG=4 on XeSS-FG's generic path (maximum 1)" },
        { 3, 0, 0, 0, "the maximum not known" },
        { 3, 0, 4, 0, "the maximum not known, with XESS_FG" },
        { 1, 3, 1, 2, "XESS_FG=1 is no override" },
    };
    for (const auto& c : t)
        Ok(PresentsPerFrame(c.ask, c.sup, c.xessFg) == c.want, "%s: %d Presents per rendered frame, want %d", c.what,
           PresentsPerFrame(c.ask, c.sup, c.xessFg), c.want);
}

static void TestReads()
{
    // the header's reading of the variable's text against what vkd3d-proton's code takes from the environment
    static const char* const texts[] = { "1", "2", "3", "6", "16", "17", "0", "abc", "0x10", "0x11", "010", " 6", "6 ", "+6", "-1", "6.5",
                                         "1234567", "12345678", "0000003", "00000003", "3 frames", "" };
    for (const char* s : texts)
    {
        SetVar(s);
        const int reads = Vkd3dReadsLatency(s), takes = Vkd3dTakes();
        Ok((reads ? reads : kVkd3dLatency) == takes, "\"%s\": Vkd3dReadsLatency %d, vkd3d-proton takes %d", s, reads, takes);
    }
    SetVar(nullptr);
    Ok(Vkd3dReadsLatency(nullptr) == 0 && Vkd3dTakes() == kVkd3dLatency, "not set: the default");
    // what counts as vkd3d-proton's default although it is set
    for (const char* s : { "3", " 3", "0x3", "03", "3 fps" }) Ok(Vkd3dReadsLatency(s) == kVkd3dLatency, "\"%s\" reads as the default", s);
    // ... and what does not: vkd3d-proton reads at most 7 characters, so this text is not a 3 to it (it keeps its default
    // all the same); to Decide it is something the user set
    Ok(Vkd3dReadsLatency("3 frames") == 0, "\"3 frames\" is longer than vkd3d-proton reads");

    // the images: vkd3d-proton has no range for them, only the surface's
    static const char* const images[] = { "5", "3", "4", "8", "16", "100", "2", "1", "0", "abc", "0x5", "010", " 5", "5 ", "+5", "-1", "5.5",
                                          "123456789012345", "1234567890123456", "000000000000005", "0000000000000005", "5 images", "" };
    static const struct { uint32_t lo, hi; } surfaces[] = { { 3, 0 }, { 2, 0 }, { 4, 0 }, { 3, 4 }, { 2, 8 }, { 1, 0 } };
    for (const char* s : images)
        for (const auto& sf : surfaces)
        {
            SetImg(s);
            const int64_t reads = Vkd3dReadsImages(s);
            uint32_t want = reads < 0 ? (std::max)(3u, sf.lo) : (std::max)(sf.lo, (uint32_t) reads);
            if (sf.hi && want > sf.hi) want = sf.hi;
            const uint32_t takes = Vkd3dTakesImages(sf.lo, sf.hi);
            Ok(want == takes, "\"%s\" on a surface of %u to %u: Vkd3dReadsImages %lld gives %u, vkd3d-proton takes %u", s, sf.lo, sf.hi,
               (long long) reads, want, takes);
        }
    SetImg(nullptr);
    Ok(Vkd3dReadsImages(nullptr) == -1 && Vkd3dTakesImages() == 3 && Vkd3dTakesImages(4, 0) == 4 && Vkd3dTakesImages(2, 0) == 3,
       "not set: 3, or the surface's minimum where that is more");
    // a text vkd3d-proton cannot make a number of asks for the surface's minimum alone, which can be less than its own 3
    SetImg("abc");
    Ok(Vkd3dReadsImages("abc") == 0 && Vkd3dTakesImages(2, 0) == 2, "\"abc\": 0, so the surface's minimum");
    SetImg(nullptr);
}

static void TestSwitch()
{
    static const Automatic all[] = { AutoNothing, AutoImages, AutoLatency, AutoBoth };
    // what the switches mean while they are not set: one of the four, by kAutomatic
    Ok(UnsetLatency(AutoNothing) == Off && UnsetImages(AutoNothing) == Off, "AutoNothing: both off");
    Ok(UnsetLatency(AutoImages) == Off && UnsetImages(AutoImages) == Auto, "AutoImages: the images");
    Ok(UnsetLatency(AutoLatency) == Auto && UnsetImages(AutoLatency) == Off, "AutoLatency: the frame latency");
    Ok(UnsetLatency(AutoBoth) == Auto && UnsetImages(AutoBoth) == Auto, "AutoBoth: both");
    Ok(ParseLatency(nullptr).mode == UnsetLatency(kAutomatic) && ParseImages(nullptr).mode == UnsetImages(kAutomatic),
       "not set: what kAutomatic says");
    for (Automatic a : all)
    {
        for (const char* s : { (const char*) nullptr, "" })
        {
            const Switch lat = ParseLatency(s, a), img = ParseImages(s, a);
            Ok(lat.mode == UnsetLatency(a) && !lat.given && !lat.bad && lat.number == 0, "[%d] the frame latency's switch not set", (int) a);
            Ok(img.mode == UnsetImages(a) && !img.given && !img.bad && img.number == 0, "[%d] the images' switch not set", (int) a);
        }
        // a switch that is set means the same whatever is automatic
        for (const char* s : { "auto", "AUTO", "Auto" })
            Ok(ParseLatency(s, a).mode == Auto && ParseLatency(s, a).given && ParseImages(s, a).mode == Auto && ParseImages(s, a).given, "[%d] %s: auto", (int) a, s);
        for (const char* s : { "off", "OFF", "0" })
            Ok(ParseLatency(s, a).mode == Off && ParseLatency(s, a).given && ParseImages(s, a).mode == Off && ParseImages(s, a).given, "[%d] %s: off", (int) a, s);
        for (int n = 1; n <= 16; ++n)
        {
            char s[8];
            snprintf(s, sizeof(s), "%d", n);
            const Switch lat = ParseLatency(s, a), img = ParseImages(s, a);
            Ok(lat.mode == Fixed && lat.number == n && lat.given && !lat.bad, "[%d] the frame latency %s: that number", (int) a, s);
            if (n >= kImagesMin && n <= kImagesMax) Ok(img.mode == Fixed && img.number == n && img.given && !img.bad, "[%d] %s images: that number", (int) a, s);
            else Ok(img.bad && !img.given && img.mode == UnsetImages(a) && img.number == 0, "[%d] %s images: refused, as if not set", (int) a, s);
        }
        Ok(ParseLatency("06", a).mode == Fixed && ParseLatency("06", a).number == 6 && ParseImages("05", a).number == 5, "[%d] 06: 6, 05: 5", (int) a);
        for (const char* s : { "17", "00", "6x", "-3", "abc", " 6", "6 ", "0x6", "on", "1e1", "99999999999999999999", "(too long)" })
        {
            const Switch lat = ParseLatency(s, a), img = ParseImages(s, a);
            Ok(lat.bad && !lat.given && lat.mode == UnsetLatency(a) && lat.number == 0, "[%d] the frame latency \"%s\": refused, as if not set", (int) a, s);
            Ok(img.bad && !img.given && img.mode == UnsetImages(a) && img.number == 0, "[%d] \"%s\" images: refused, as if not set", (int) a, s);
        }
    }
    // from the environment, as the shim reads them at its start
    SetEnvironmentVariableA(kLatencySwitch, nullptr);
    SetEnvironmentVariableA(kImagesSwitch, nullptr);
    Ok(ReadLatencySwitch().mode == UnsetLatency() && !ReadLatencySwitch().given && ReadImagesSwitch().mode == UnsetImages() && !ReadImagesSwitch().given,
       "neither switch in the environment");
    SetEnvironmentVariableA(kLatencySwitch, "6");
    SetEnvironmentVariableA(kImagesSwitch, "auto");
    Ok(ReadLatencySwitch().mode == Fixed && ReadLatencySwitch().number == 6 && ReadImagesSwitch().mode == Auto, "IGDEXT_XEFG_LATENCY_FRAMES=6, IGDEXT_XEFG_SWAPCHAIN_IMAGES=auto");
    SetEnvironmentVariableA(kLatencySwitch, "off");
    SetEnvironmentVariableA(kImagesSwitch, "6");
    Ok(ReadLatencySwitch().mode == Off && ReadLatencySwitch().given && ReadImagesSwitch().mode == Fixed && ReadImagesSwitch().number == 6, "off, and 6 images");
    const std::string longText(40, '6');
    SetEnvironmentVariableA(kLatencySwitch, longText.c_str());
    SetEnvironmentVariableA(kImagesSwitch, longText.c_str());
    Ok(ReadLatencySwitch().bad && ReadImagesSwitch().bad, "a text that is too long for a switch: refused");
    SetEnvironmentVariableA(kLatencySwitch, nullptr);
    SetEnvironmentVariableA(kImagesSwitch, nullptr);
}

static Switch Sw(Mode mode, int number = 0, bool given = true)
{
    Switch s;
    s.mode = mode;
    s.number = number;
    s.given = given;
    return s;
}

static Inputs In(Mode mode, int fixed, const char* var, bool pacing, bool packageFg, uint32_t ask, uint32_t sup, int xessFg)
{
    Inputs in;
    in.sw = Sw(mode, fixed);
    in.varSet = var != nullptr && *var;
    in.varFrames = Vkd3dReadsLatency(var);
    in.pacing = pacing;
    in.packageFg = packageFg;
    in.ask = ask;
    in.sup = sup;
    in.xessFg = xessFg;
    return in;
}

static void TestDecide()
{
    static const struct { Mode mode; int fixed; const char* var; bool pacing, packageFg; uint32_t ask, sup; int xessFg; int frames; Why why; const char* what; } t[] = {
        // automatic: a game's own XeSS-FG with the shim's low latency on
        { Auto, 0, nullptr, true, false, 3, 3, 0, 6, WhyAuto, "4x, the variable not set" },
        { Auto, 0, "3", true, false, 3, 3, 0, 6, WhyAuto, "4x on SteamOS, whose session sets 3" },
        { Auto, 0, "0x3", true, false, 3, 3, 0, 6, WhyAuto, "4x, the variable reads as 3" },
        { Auto, 0, nullptr, true, false, 1, 3, 4, 6, WhyAuto, "Cyberpunk 2077 with XESS_FG=4" },
        { Auto, 0, nullptr, true, false, 1, 1, 0, 4, WhyAuto, "2x" },
        { Auto, 0, nullptr, true, false, 3, 3, 3, 5, WhyAuto, "XESS_FG=3" },
        { Auto, 0, nullptr, true, false, 4, 4, 5, 7, WhyAuto, "XESS_FG=5" },
        { Auto, 0, nullptr, true, false, 7, 7, 8, 10, WhyAuto, "XESS_FG=8" },
        // automatic, and nothing set
        { Auto, 0, nullptr, false, false, 3, 3, 0, 0, WhyNoPacing, "the low latency off" },
        { Auto, 0, nullptr, true, true, 3, 3, 0, 0, WhyPackageFg, "the package's frame generation DLL" },
        { Auto, 0, nullptr, false, true, 3, 3, 0, 0, WhyPackageFg, "the package's frame generation DLL, the low latency off" },
        { Auto, 0, nullptr, true, false, 3, 0, 0, 0, WhyUnknown, "XeSS-FG's maximum not known" },
        // the user's variable decides, also against the package's own number
        { Auto, 0, "8", true, false, 3, 3, 0, 0, WhyUser, "the user's 8" },
        { Auto, 0, "2", true, false, 3, 3, 0, 0, WhyUser, "the user's 2" },
        { Auto, 0, "abc", true, false, 3, 3, 0, 0, WhyUser, "a text vkd3d-proton does not take" },
        { Auto, 0, "0", true, false, 3, 3, 0, 0, WhyUser, "the user's 0" },
        { Fixed, 6, "8", true, false, 3, 3, 0, 0, WhyUser, "the user's 8 against IGDEXT_XEFG_LATENCY_FRAMES=6" },
        // the package's switch: off
        { Off, 0, nullptr, true, false, 3, 3, 0, 0, WhyOff, "off" },
        { Off, 0, "3", true, false, 3, 3, 0, 0, WhyOff, "off on SteamOS" },
        { Off, 0, "8", true, false, 3, 3, 0, 0, WhyOff, "off, with the user's 8" },
        // the package's switch: a number, on every route and without the low latency
        { Fixed, 6, nullptr, true, false, 3, 3, 0, 6, WhyFixed, "6" },
        { Fixed, 6, "3", true, false, 3, 3, 0, 6, WhyFixed, "6 on SteamOS" },
        { Fixed, 8, nullptr, false, false, 3, 3, 0, 8, WhyFixed, "8 with the low latency off" },
        { Fixed, 5, nullptr, true, true, 3, 3, 0, 5, WhyFixed, "5 for the package's frame generation DLL" },
        { Fixed, 12, nullptr, true, false, 3, 0, 0, 12, WhyFixed, "12 with the maximum not known" },
        { Fixed, 2, nullptr, true, false, 3, 3, 0, 2, WhyFixed, "2, below the default, because it was asked for" },
        { Fixed, 16, nullptr, true, false, 3, 3, 0, 16, WhyFixed, "16" },
        { Fixed, 3, nullptr, true, false, 3, 3, 0, 0, WhyDefault, "3 is the default: nothing to set" },
        { Fixed, 3, "3", true, false, 3, 3, 0, 0, WhyDefault, "3 on SteamOS: nothing to set" },
    };
    for (const auto& c : t)
    {
        const Inputs in = In(c.mode, c.fixed, c.var, c.pacing, c.packageFg, c.ask, c.sup, c.xessFg);
        const Decision d = Decide(in);
        Ok(d.frames == c.frames && d.why == c.why, "%s: %d (why %d), want %d (why %d)", c.what, d.frames, (int) d.why, c.frames, (int) c.why);
        Ok(d.frames == 0 || (d.frames >= 1 && d.frames <= kVkd3dLatencyMax), "%s: %d is a number vkd3d-proton takes", c.what, d.frames);
        // never below the default by itself
        Ok(d.why != WhyAuto || d.frames > kVkd3dLatency, "%s: the automatic number %d is above the default", c.what, d.frames);
        char line[640] = {};
        Describe(in, d, c.var ? c.var : "", line, sizeof(line));
        Ok(strlen(line) > 30 && strlen(line) < sizeof(line) - 1 && !strncmp(line, "swap chain latency: ", 20), "%s: the log's line [%s]", c.what, line);
        Ok((d.frames != 0) == (strstr(line, "not changed") == nullptr), "%s: the line says whether the variable changes [%s]", c.what, line);
    }
    // every combination: the automatic number only for a game's own XeSS-FG with the low latency on and no number of
    // the user's; the user's number never touched
    static const char* const vars[] = { nullptr, "3", "1", "2", "6", "16", "abc" };
    int bad = 0;
    for (int mode = Auto; mode <= Fixed; ++mode)
        for (int fixed = 1; fixed <= 16; ++fixed)
            for (const char* var : vars)
                for (int pacing = 0; pacing < 2; ++pacing)
                    for (int pkg = 0; pkg < 2; ++pkg)
                        for (uint32_t sup = 0; sup <= 7; ++sup)
                            for (int fg = 0; fg <= 8; ++fg)
                            {
                                const Inputs in = In((Mode) mode, mode == Fixed ? fixed : 0, var, pacing != 0, pkg != 0, sup, sup, fg);
                                const Decision d = Decide(in);
                                const bool users = in.varSet && in.varFrames != kVkd3dLatency;
                                if (users && d.frames) ++bad;
                                if (mode == Off && d.frames) ++bad;
                                if (d.why == WhyAuto && (!pacing || pkg || mode != Auto || sup < 1 || d.frames <= kVkd3dLatency)) ++bad;
                                if (mode == Fixed && !users && d.frames != (fixed == kVkd3dLatency ? 0 : fixed)) ++bad;
                                if (d.frames < 0 || d.frames > kVkd3dLatencyMax) ++bad;
                            }
    Ok(bad == 0, "%d combinations break a rule", bad);
}

static ImagesInputs Im(Mode mode, int fixed, const char* var, int ours, bool packageFg, int presents)
{
    ImagesInputs in;
    in.sw = Sw(mode, fixed);
    in.varSet = var != nullptr && *var;
    in.varReads = in.varSet ? Vkd3dReadsImages(var) : -1;
    in.ours = ours;
    in.packageFg = packageFg;
    in.presents = presents;
    return in;
}

static void TestDecideImages()
{
    static const struct { Mode mode; int fixed; const char* var; int ours; bool packageFg; int presents; int images; ImagesWhy why; const char* what; } t[] = {
        // automatic: a game's own XeSS-FG, whatever the multiplier and with or without the low latency
        { Auto, 0, nullptr, 0, false, 4, 5, ImgAuto, "4x, the variable not set" },
        { Auto, 0, nullptr, 0, false, 2, 5, ImgAuto, "2x" },
        { Auto, 0, nullptr, 0, false, 8, 5, ImgAuto, "8x" },
        { Auto, 0, nullptr, 0, false, 0, 5, ImgAuto, "XeSS-FG's maximum not known" },
        { Auto, 0, "5", 5, false, 4, 0, ImgAlready, "a second initialization: the variable holds this shim's 5" },
        { Auto, 0, nullptr, 0, true, 4, 0, ImgPackageFg, "the package's frame generation DLL" },
        { Auto, 0, "5", 5, true, 4, 0, ImgPackageFg, "the package's frame generation DLL after the game's own XeSS-FG: the 5 stays" },
        // the user's variable decides
        { Auto, 0, "4", 0, false, 4, 0, ImgUser, "the user's 4" },
        { Auto, 0, "3", 0, false, 4, 0, ImgUser, "the user's 3: nothing exports this variable, so a 3 is the user's" },
        { Auto, 0, "5", 0, false, 4, 0, ImgUser, "the user's 5" },
        { Auto, 0, "abc", 0, false, 4, 0, ImgUser, "a text of the user's that vkd3d-proton makes 0 of" },
        { Auto, 0, "12345678901234567890", 0, false, 4, 0, ImgUser, "a text of the user's that vkd3d-proton does not read" },
        { Fixed, 6, "4", 0, false, 4, 0, ImgUser, "the user's 4 against IGDEXT_XEFG_SWAPCHAIN_IMAGES=6" },
        { Auto, 0, "7", 5, false, 4, 0, ImgUser, "this shim set 5, somebody made it 7 since: not ours any more" },
        // the package's switch: off
        { Off, 0, nullptr, 0, false, 4, 0, ImgOff, "off" },
        { Off, 0, "4", 0, false, 4, 0, ImgOff, "off, with the user's 4" },
        // the package's switch: a number, on every route
        { Fixed, 6, nullptr, 0, false, 4, 6, ImgFixed, "6" },
        { Fixed, 4, nullptr, 0, true, 4, 4, ImgFixed, "4 for the package's frame generation DLL" },
        { Fixed, 8, nullptr, 0, false, 0, 8, ImgFixed, "8 with the maximum not known" },
        { Fixed, 6, "6", 6, false, 4, 0, ImgAlready, "6 once more" },
        { Fixed, 3, nullptr, 0, false, 4, 0, ImgDefault, "3 is what vkd3d-proton asks for: nothing to set" },
    };
    for (const auto& c : t)
    {
        const ImagesInputs in = Im(c.mode, c.fixed, c.var, c.ours, c.packageFg, c.presents);
        const ImagesDecision d = DecideImages(in);
        Ok(d.images == c.images && d.why == c.why, "images, %s: %d (why %d), want %d (why %d)", c.what, d.images, (int) d.why, c.images, (int) c.why);
        char line[640] = {};
        DescribeImages(in, d, c.var ? c.var : "", line, sizeof(line));
        Ok(strlen(line) > 30 && strlen(line) < sizeof(line) - 1 && !strncmp(line, "swap chain images: ", 19), "images, %s: the log's line [%s]", c.what, line);
        Ok((d.images != 0) == (strstr(line, "from here on") != nullptr), "images, %s: the line says whether the variable changes [%s]", c.what, line);
    }
    // every combination
    static const char* const vars[] = { nullptr, "3", "4", "5", "6", "8", "0", "abc", "12345678901234567890" };
    int bad = 0;
    for (int mode = Auto; mode <= Fixed; ++mode)
        for (int fixed = kImagesMin; fixed <= kImagesMax; ++fixed)
            for (const char* var : vars)
                for (int ours : { 0, 5, 6 })
                    for (int pkg = 0; pkg < 2; ++pkg)
                        for (int presents = 0; presents <= 8; ++presents)
                        {
                            const ImagesInputs in = Im((Mode) mode, mode == Fixed ? fixed : 0, var, ours, pkg != 0, presents);
                            const ImagesDecision d = DecideImages(in);
                            const bool mine = ours > 0 && in.varSet && in.varReads == ours;
                            const bool users = in.varSet && !mine;
                            if (users && d.images) ++bad;                                         // the user's text is never changed
                            if (mode == Off && d.images) ++bad;
                            if (d.why == ImgAuto && (pkg || mode != Auto || d.images != kImages)) ++bad;
                            if (d.why == ImgFixed && (mode != Fixed || d.images != fixed)) ++bad;
                            if (d.images && (d.images < kImagesMin || d.images > kImagesMax)) ++bad;
                            if (d.images && mine && d.images == ours) ++bad;                      // nothing is set twice
                            if (d.images == kVkd3dImages && !mine) ++bad;                         // vkd3d-proton's own number is never set
                        }
    Ok(bad == 0, "images: %d combinations break a rule", bad);
}

static void TestLines()
{
    // the lines of the cases a user meets most, as they are written
    char line[640];
    Inputs in = In(Auto, 0, "3", true, false, 3, 3, 4);
    Describe(in, Decide(in), "3", line, sizeof(line));
    Ok(!strcmp(line, "swap chain latency: VKD3D_SWAPCHAIN_LATENCY_FRAMES=6 for the swap chain XeSS-FG creates now: 4 Presents per rendered "
                     "frame + 2 (3 interpolated frames at most: XESS_FG=4, XeSS-FG's maximum 3); it was 3 and is that again after the call"),
       "the line at 4x on SteamOS: [%s]", line);
    in = In(Auto, 0, "8", true, false, 3, 3, 0);
    Describe(in, Decide(in), "8", line, sizeof(line));
    Ok(!strcmp(line, "swap chain latency: not changed: VKD3D_SWAPCHAIN_LATENCY_FRAMES=8 is set in the launch options or the environment and "
                     "decides"),
       "the line with the user's 8: [%s]", line);
    in = In(Auto, 0, nullptr, true, false, UINT32_MAX, 3, 0);
    Describe(in, Decide(in), "", line, sizeof(line));
    Ok(strstr(line, "the game asks for the maximum, XeSS-FG's is 3") && strstr(line, "it was not set and is taken away again"),
       "the line for a game that asks for the maximum: [%s]", line);
    printf("  example: %s\n", line);
    in = In(Auto, 0, nullptr, false, false, 3, 3, 0);
    Describe(in, Decide(in), "", line, sizeof(line));
    printf("  example: %s\n", line);
    in = In(Auto, 0, nullptr, true, true, 3, 3, 0);
    Describe(in, Decide(in), "", line, sizeof(line));
    printf("  example: %s\n", line);
    // off because it is set to off, and off because nothing is automatic
    in = In(Off, 0, "3", true, false, 3, 3, 0);
    Describe(in, Decide(in), "3", line, sizeof(line));
    Ok(!strcmp(line, "swap chain latency: not changed (IGDEXT_XEFG_LATENCY_FRAMES=off)"), "the line for off: [%s]", line);
    in.sw.given = false;
    Describe(in, Decide(in), "3", line, sizeof(line));
    Ok(!strcmp(line, "swap chain latency: not changed (IGDEXT_XEFG_LATENCY_FRAMES=auto or 1 to 16 sets a number)"), "the line where nothing is automatic: [%s]", line);

    ImagesInputs im = Im(Auto, 0, nullptr, 0, false, 4);
    DescribeImages(im, DecideImages(im), "", line, sizeof(line));
    Ok(!strcmp(line, "swap chain images: VKD3D_SWAPCHAIN_IMAGES=5 from here on, for every swap chain this process creates (vkd3d-proton asks for 3 "
                     "by itself; it reads the variable whenever it makes the Vulkan swap chain, first at the first Present)"),
       "the images' line: [%s]", line);
    printf("  example: %s\n", line);
    im = Im(Auto, 0, "4", 0, false, 4);
    DescribeImages(im, DecideImages(im), "4", line, sizeof(line));
    Ok(!strcmp(line, "swap chain images: not changed: VKD3D_SWAPCHAIN_IMAGES=4 is set in the launch options or the environment and decides"),
       "the images' line with the user's 4: [%s]", line);
    im = Im(Auto, 0, "12345678901234567890", 0, false, 4);
    DescribeImages(im, DecideImages(im), "12345678901234567890", line, sizeof(line));
    Ok(strstr(line, "vkd3d-proton reads nothing from it and asks for 3") != nullptr, "the images' line with a text vkd3d-proton does not read: [%s]", line);
    im = Im(Auto, 0, "5", 5, false, 4);
    DescribeImages(im, DecideImages(im), "5", line, sizeof(line));
    Ok(!strcmp(line, "swap chain images: VKD3D_SWAPCHAIN_IMAGES=5 stays from an earlier initialization"), "the images' line at a second initialization: [%s]", line);
    im = Im(Off, 0, nullptr, 0, false, 4);
    DescribeImages(im, DecideImages(im), "", line, sizeof(line));
    Ok(!strcmp(line, "swap chain images: not changed (IGDEXT_XEFG_SWAPCHAIN_IMAGES=off)"), "the images' line for off: [%s]", line);
    im.sw.given = false;
    DescribeImages(im, DecideImages(im), "", line, sizeof(line));
    Ok(!strcmp(line, "swap chain images: not changed (IGDEXT_XEFG_SWAPCHAIN_IMAGES=auto or 3 to 8 sets them)"), "the images' line where nothing is automatic: [%s]", line);
    im = Im(Auto, 0, nullptr, 0, true, 4);
    DescribeImages(im, DecideImages(im), "", line, sizeof(line));
    printf("  example: %s\n", line);
}

static void TestBracket()
{
    static const char* const olds[] = { nullptr, "3", "0x3", " 3" };
    for (const char* old : olds)
    {
        const std::string name = old ? old : "<not set>";
        SetVar(old);
        const std::string before = Var();
        Bracket b;
        Ok(Begin(b, 6) == BeganSet && Vkd3dTakes() == 6, "[%s] in the call: vkd3d-proton takes %d, want 6", name.c_str(), Vkd3dTakes());
        // a second initialization inside the first one (a plug-in that hooks the DXGI factory): the first one's number
        Ok(Begin(b, 8) == BeganInside && Vkd3dTakes() == 6, "[%s] in a call inside it: %d, want 6", name.c_str(), Vkd3dTakes());
        Ok(End(b) && Vkd3dTakes() == 6, "[%s] the inner call returned: still %d, want 6", name.c_str(), Vkd3dTakes());
        Ok(End(b) && Var() == before && Vkd3dTakes() == kVkd3dLatency, "[%s] after the call: [%s], vkd3d-proton takes %d", name.c_str(),
           Var().c_str(), Vkd3dTakes());
        Ok(b.depth == 0 && !b.set, "[%s] nothing left in the bracket (depth %d)", name.c_str(), b.depth);
        // nothing to set: the variable is not touched, also not by a call inside
        Ok(Begin(b, 0) == BeganNothing && Var() == before, "[%s] nothing to set: [%s]", name.c_str(), Var().c_str());
        Ok(Begin(b, 6) == BeganInside && Var() == before, "[%s] a call inside one that set nothing: [%s]", name.c_str(), Var().c_str());
        Ok(End(b) && End(b) && Var() == before && b.depth == 0, "[%s] after both: [%s]", name.c_str(), Var().c_str());
        // and once more: the bracket can be used again
        Ok(Begin(b, 16) == BeganSet && Vkd3dTakes() == 16 && End(b) && Var() == before, "[%s] a second swap chain: [%s]", name.c_str(),
           Var().c_str());
    }
    SetVar(nullptr);
}

static void TestCalls()
{
    Bracket b;
    Why why;
    std::string line;
    const Switch off = ParseLatency("off"), six = ParseLatency("6"), automatic = ParseLatency("auto");
    // SteamOS: the session's 3
    SetVar("3");
    Ok(Call(ParseLatency(nullptr, AutoLatency), true, false, 3, 3, 0, b, &why) == 6 && why == WhyAuto, "SteamOS, 4x, the switch not set where the frame latency is automatic: 6");
    Ok(Call(ParseLatency(nullptr, AutoBoth), true, false, 3, 3, 0, b, &why) == 6 && why == WhyAuto, "... where both are: 6");
    Ok(Call(ParseLatency("off", AutoBoth), true, false, 3, 3, 0, b, &why) == 3 && why == WhyOff, "... where both are, switched off: 3");
    Ok(Call(ParseLatency(nullptr, AutoImages), true, false, 3, 3, 0, b, &why) == 3 && why == WhyOff, "... where the images are: 3");
    Ok(Call(ParseLatency(nullptr, AutoNothing), true, false, 3, 3, 0, b, &why) == 3 && why == WhyOff, "... where nothing is: 3");
    Ok(Var() == "3", "SteamOS, afterwards: [%s]", Var().c_str());
    Ok(Call(automatic, true, false, 3, 3, 0, b, &why) == 6 && why == WhyAuto && Var() == "3", "SteamOS, 4x, auto: 6 in the call, 3 after");
    Ok(Call(off, true, false, 3, 3, 0, b, &why) == 3 && why == WhyOff && Var() == "3", "SteamOS, off: 3");
    Ok(Call(six, false, true, 3, 3, 0, b, &why) == 6 && why == WhyFixed && Var() == "3", "SteamOS, =6 on an FSR route: 6 in the call, 3 after");
    Ok(Call(automatic, true, true, 3, 3, 0, b, &why) == 3 && why == WhyPackageFg && Var() == "3", "SteamOS, an FSR route: 3");
    Ok(Call(automatic, false, false, 3, 3, 0, b, &why) == 3 && why == WhyNoPacing && Var() == "3", "SteamOS, the low latency off: 3");
    // the user's number in the launch options
    SetVar("8");
    Ok(Call(automatic, true, false, 3, 3, 0, b, &why, &line) == 8 && why == WhyUser && Var() == "8", "the user's 8 stays: [%s]", line.c_str());
    Ok(Call(six, true, false, 3, 3, 0, b, &why) == 8 && why == WhyUser && Var() == "8", "the user's 8 stays against =6");
    SetVar("1");
    Ok(Call(automatic, true, false, 3, 3, 0, b, &why) == 1 && why == WhyUser && Var() == "1", "the user's 1 stays");
    // a text that is longer than anything vkd3d-proton reads: the user's, untouched
    const std::string longText(100, '7');
    SetVar(longText.c_str());
    Ok(Call(automatic, true, false, 3, 3, 0, b, &why) == 3 && why == WhyUser && Var() == longText, "a long text of the user's stays");
    // no session variable (a desktop session)
    SetVar(nullptr);
    Ok(Call(automatic, true, false, 3, 3, 0, b, &why) == 6 && why == WhyAuto && Var() == "<not set>", "not set: 6 in the call, not set after");
    Ok(Call(automatic, true, false, 1, 3, 4, b, &why) == 6 && Var() == "<not set>", "Cyberpunk 2077 with XESS_FG=4: 6");
    Ok(Call(automatic, true, false, 1, 1, 0, b, &why) == 4 && Var() == "<not set>", "2x: 4");
    Ok(Vkd3dTakes() == kVkd3dLatency, "a swap chain created later, without XeSS-FG: the default");
}

static void TestKeep()
{
    ImagesWhy why;
    std::string line;
    const Switch off = ParseImages("off"), six = ParseImages("6"), three = ParseImages("3"), automatic = ParseImages("auto");
    SetImg(nullptr);
    // what the switch means while it is not set
    { Kept k; Ok(CallImages(ParseImages(nullptr, AutoImages), false, 4, k, &why) == 5 && why == ImgAuto && Img() == "5", "the switch not set where the images are automatic: 5"); }
    SetImg(nullptr);
    { Kept k; Ok(CallImages(ParseImages(nullptr, AutoBoth), false, 4, k, &why) == 5 && why == ImgAuto && Img() == "5", "... where both are: 5"); }
    SetImg(nullptr);
    { Kept k; Ok(CallImages(ParseImages("off", AutoBoth), false, 4, k, &why) == 3 && why == ImgOff && Img() == "<not set>", "... where both are, switched off: 3"); }
    { Kept k; Ok(CallImages(ParseImages(nullptr, AutoLatency), false, 4, k, &why) == 3 && why == ImgOff && Img() == "<not set>", "... where the frame latency is: 3"); }
    { Kept k; Ok(CallImages(ParseImages(nullptr, AutoNothing), false, 4, k, &why) == 3 && why == ImgOff && Img() == "<not set>", "... where nothing is: 3"); }
    // set at the first initialization, and it stays: the Vulkan swap chain is made later and made anew
    {
        Kept k;
        Ok(Vkd3dTakesImages() == 3, "before XeSS-FG is initialized: 3");
        Ok(CallImages(automatic, false, 4, k, &why, &line) == 5 && why == ImgAuto && Img() == "5" && k.images == 5, "auto: 5 after the call [%s]", line.c_str());
        Ok(Vkd3dTakesImages() == 5 && Vkd3dTakesImages(2, 0) == 5 && Vkd3dTakesImages(6, 0) == 6 && Vkd3dTakesImages(3, 4) == 4,
           "a Vulkan swap chain made any time later: 5, or what the surface allows");
        Ok(CallImages(automatic, false, 4, k, &why, &line) == 5 && why == ImgAlready && Img() == "5", "a second initialization: nothing to do [%s]", line.c_str());
        Ok(CallImages(automatic, true, 4, k, &why) == 5 && why == ImgPackageFg && Img() == "5", "then the package's frame generation DLL: the 5 stays");
        // somebody else changes it afterwards: theirs from then on
        SetImg("7");
        Ok(CallImages(automatic, false, 4, k, &why) == 7 && why == ImgUser && Img() == "7", "changed by somebody else since: left alone");
    }
    // the user's variable: never changed, whatever it holds
    static const struct { const char* text; uint32_t takes; } users[] = { { "4", 4 }, { "3", 3 }, { "5", 5 }, { "8", 8 }, { "0", 3 }, { "abc", 3 },
                                                                          { "0x6", 6 }, { "12345678901234567890", 3 } };
    for (const auto& u : users)
    {
        Kept k;
        SetImg(u.text);
        Ok(CallImages(automatic, false, 4, k, &why) == u.takes && why == ImgUser && Img() == u.text && k.images == 0, "the user's \"%s\" stays against auto", u.text);
        Ok(CallImages(six, false, 4, k, &why) == u.takes && why == ImgUser && Img() == u.text && k.images == 0, "the user's \"%s\" stays against =6", u.text);
    }
    {
        Kept k;
        const std::string longText(100, '5');
        SetImg(longText.c_str());
        Ok(CallImages(automatic, false, 4, k, &why, &line) == 3 && why == ImgUser && Img() == longText, "a long text of the user's stays [%s]", line.c_str());
        Ok(line.find("reads nothing") != std::string::npos, "... and the line says that vkd3d-proton reads nothing from it");
    }
    // an empty variable is no variable (for vkd3d-proton too)
    {
        Kept k;
        SetImg("");
        Ok(CallImages(automatic, false, 4, k, &why) == 5 && why == ImgAuto, "an empty variable: as not set");
    }
    // the switch
    SetImg(nullptr);
    { Kept k; Ok(CallImages(off, false, 4, k, &why) == 3 && why == ImgOff && Img() == "<not set>", "off: 3, nothing set"); }
    { Kept k; Ok(CallImages(three, false, 4, k, &why) == 3 && why == ImgDefault && Img() == "<not set>", "=3: nothing set"); }
    { Kept k; Ok(CallImages(six, true, 0, k, &why) == 6 && why == ImgFixed && Img() == "6", "=6 on an FSR route: 6"); }
    SetImg(nullptr);
    { Kept k; Ok(CallImages(automatic, true, 4, k, &why) == 3 && why == ImgPackageFg && Img() == "<not set>", "auto on an FSR route: nothing set"); }
    // the two variables do not touch each other: the frame latency's goes back after the call, the images' stays
    {
        Kept k;
        Bracket b;
        Why lw;
        SetVar("3");
        SetImg(nullptr);
        Ok(Call(ParseLatency("auto"), true, false, 3, 3, 0, b, &lw) == 6 && Img() == "<not set>", "the frame latency's call leaves the images' variable alone");
        Ok(CallImages(automatic, false, 4, k, &why) == 5 && Var() == "3" && Vkd3dTakes() == 3, "the images' call leaves the frame latency's variable alone");
    }
    // both at one initialization call, as the hook makes it where both are automatic: inside the call vkd3d-proton
    // takes the frame latency (the D3D12 swap chain is created there), after it the images (the Vulkan swap chain
    // comes with the first Present), and only the images' variable is left
    {
        Kept k;
        Bracket b;
        ImagesInputs im;
        char var[64];
        bool failed = false;
        SetVar("3");
        SetImg(nullptr);
        Inputs in = In(Auto, 0, "3", true, false, 3, 3, 0);
        in.sw = ParseLatency(nullptr, AutoBoth);
        im.sw = ParseImages(nullptr, AutoBoth);
        im.presents = PresentsPerFrame(in.ask, in.sup, in.xessFg);
        const Decision d = Decide(in);
        Ok(Begin(b, d.frames) == BeganSet, "both: the frame latency is set");
        const ImagesDecision di = KeepImages(k, im, var, sizeof(var), &failed);
        Ok(d.frames == 6 && di.images == 5 && !failed && Vkd3dTakes() == 6, "both: 6 and 5 (%d, %d), and inside the call the frame latency is %d", d.frames, di.images, Vkd3dTakes());
        Ok(End(b) && Var() == "3" && Vkd3dTakes() == 3 && Img() == "5" && Vkd3dTakesImages() == 5, "both, after the call: the frame latency's variable [%s], the images' [%s]", Var().c_str(), Img().c_str());
    }
    SetVar(nullptr);
    SetImg(nullptr);
}

static Bracket g_shared;
static Kept g_sharedKept;
static DWORD WINAPI Worker(void*)
{
    const Switch automatic = ParseImages("auto");
    for (int i = 0; i < 20000; ++i)
    {
        Begin(g_shared, 6);
        ImagesInputs in;
        char var[64];
        bool failed = false;
        in.sw = automatic;
        in.presents = 4;
        KeepImages(g_sharedKept, in, var, sizeof(var), &failed);
        if (i % 64 == 0) SwitchToThread();
        End(g_shared);
    }
    return 0;
}

static void TestThreads()
{
    // several threads inside initialization calls at once: the frame latency's variable is back when all have
    // returned, the images' variable holds the number
    SetVar("3");
    SetImg(nullptr);
    HANDLE h[4];
    for (HANDLE& t : h) t = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    WaitForMultipleObjects(4, h, TRUE, INFINITE);
    for (HANDLE t : h) CloseHandle(t);
    Ok(g_shared.depth == 0 && !g_shared.set && Var() == "3", "4 threads, 20000 calls each: depth %d, the variable [%s]", g_shared.depth,
       Var().c_str());
    Ok(g_sharedKept.images == 5 && Img() == "5", "... and the images' variable [%s]", Img().c_str());
    SetVar(nullptr);
    SetImg(nullptr);
}

int main()
{
    static const char* const names[] = { "nothing", "the images", "the frame latency", "both" };
    printf("fglat_test: %s and %s for XeSS-FG's swap chain; automatic as built: %s\n", kImagesVar, kLatencyVar, names[kAutomatic]);
    printf("  Presents per rendered frame -> frame latency:");
    for (int p = 1; p <= 9; ++p) printf(" %d->%d", p, FramesFor(p));
    printf("; images: %d\n", ImagesFor(4));
    TestNumber();
    TestPresents();
    TestReads();
    TestSwitch();
    TestDecide();
    TestDecideImages();
    TestLines();
    TestBracket();
    TestCalls();
    TestKeep();
    TestThreads();
    if (g_fails) printf("fglat_test: %d of %d checks FAILED\n", g_fails, g_checks);
    else printf("fglat_test: all %d checks passed\n", g_checks);
    return g_fails ? 1 : 0;
}
