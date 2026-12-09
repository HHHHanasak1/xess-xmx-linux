#version 450
#extension GL_EXT_fragment_shading_rate : require
/* test_fsr: a vertex shader that writes the primitive shading rate (BuiltIn PrimitiveShadingRateKHR) */
void main()
{
   gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
   gl_PrimitiveShadingRateEXT = gl_ShadingRateFlag2VerticalPixelsEXT | gl_ShadingRateFlag2HorizontalPixelsEXT;
}
