/* engine.h - which application the layer's modes that are on without their switch are for.
 *
 * XMX_LAYER_FSR (fsr.h), XMX_LAYER_FILL (fill.h) and XMX_LAYER_SUBMIT_BARRIER (submit.h) are on by default, but only
 * for an application whose Vulkan engine name (VkApplicationInfo::pEngineName) is "vkd3d". vkd3d-proton names itself
 * so (libs/vkd3d/device.c; Mesa's driconf knows it by that name too), and it is the application the three were
 * measured and device-tested under (Wuthering Waves, XeSS SR + FG 4x, Arc B390, 2026-12-08). The layer is loaded
 * into every Vulkan program of a session: for any other engine an unset switch leaves everything as it was.
 *  - XMX_LAYER_FSR and XMX_LAYER_FILL: their rules hold for any application, so a switch that is set decides for
 *    every engine (fixed / cs opt another engine in, app / off turn the mode off for vkd3d-proton too).
 *  - XMX_LAYER_SUBMIT_BARRIER=drop is for vkd3d-proton only, set or not (xsub_refusal).
 * And only on the driver they were tested on, a Mesa without the XMX patches (as released, or with this project's
 * performance series, whose layout has a slot of its own in layer.c: Lf, never Lp): next to this project's patched
 * driver, which injects XeSS's kernels itself (the layer can be loaded with it: MESA=26.3 in a perf-mode or
 * stock-mode session), an unset switch leaves everything as it was too, and a switch that is set acts as on any
 * driver.
 * The two functions below are the one place that makes these tests. */
#pragma once
#include <stdbool.h>
#include <string.h>

#define XMX_ENGINE_VKD3D "vkd3d"

/* engine: VkApplicationInfo::pEngineName, NULL or "" if the application gives none */
static inline bool
xmx_engine_is_vkd3d(const char *engine)
{
   return engine && !strcmp(engine, XMX_ENGINE_VKD3D);
}

/* Whether a mode whose switch is unset may act on a device: for vkd3d-proton, and not on this project's patched
 * driver (patched_driver: the layer found its layout, layer.c: d->L == &d->Lp) */
static inline bool
xmx_default_acts(const char *engine, bool patched_driver)
{
   return xmx_engine_is_vkd3d(engine) && !patched_driver;
}

/* why a mode's default does nothing on the patched driver, for the log (sw: the switch that turns the mode on) */
#define XMX_WHY_PATCHED(sw) "the package's patched driver (not tested there); " sw " turns it on"
