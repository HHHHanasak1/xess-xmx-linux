#version 450
#ifdef PRIM
#extension GL_EXT_fragment_shading_rate : require
#endif
/* fsrtest: one triangle over the whole image; with PRIM it also writes a primitive shading rate of 2x2 */
void main()
{
   vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
   gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
#ifdef PRIM
   gl_PrimitiveShadingRateEXT = gl_ShadingRateFlag2VerticalPixelsEXT | gl_ShadingRateFlag2HorizontalPixelsEXT;
#endif
}
