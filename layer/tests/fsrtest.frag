#version 450
#extension GL_EXT_fragment_shading_rate : require
/* fsrtest: counts its invocations in the counter of its case and writes the shading rate it sees, plus one */
layout(push_constant) uniform Case { uint i; } pc;
layout(set = 0, binding = 0) buffer Count { uint n[48]; } count;
layout(location = 0) out uint o;
void main()
{
   atomicAdd(count.n[pc.i], 1u);
   o = uint(gl_ShadingRateEXT) + 1u;
}
