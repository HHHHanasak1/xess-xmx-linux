#version 450
#extension GL_EXT_fragment_shading_rate : require
/* test_fsr: a fragment shader that reads its shading rate (BuiltIn ShadingRateKHR, not the primitive's) */
layout(location = 0) out vec4 c;
void main()
{
   c = vec4(float(gl_ShadingRateEXT));
}
