/* tools.h - the developer tools of the layer: XMX_LAYER_PROF (prof.h), XMX_LAYER_PACE (pace.h), XMX_LAYER_FORCE_GRF,
 * XMX_LAYER_DRAWPROF (drawprof.h), XMX_LAYER_MEMSTATS (memstats.h), and for vkd3d-proton's descriptor heap mode
 * XMX_LAYER_HEAP_LOG (heaplog.h) and XMX_LAYER_HEAP_DUMP. They are built in only with XMX_LAYER_TOOLS=1
 * to layer/build.sh, as the layer of the debug package is; in the regular layer their functions are constant stubs, so
 * the compiler leaves out the code only they reach, and layer.c logs one line if one of their variables is set. */
#pragma once

#ifndef XMX_LAYER_TOOLS
#define XMX_LAYER_TOOLS 0
#endif
