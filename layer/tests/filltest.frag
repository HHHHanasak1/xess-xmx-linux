#version 450
/* filltest: the color of the draw after a fill: red, green and blue from the graphics push constants (at byte PC of
 * the block), alpha from the uniform buffer of the graphics descriptor set */
layout(push_constant) uniform Push { layout(offset = PC) vec4 color; } pc;
layout(set = 0, binding = 0) uniform U { uvec4 u; } ubo;
layout(location = 0) out vec4 o;
void main()
{
   o = vec4(pc.color.rgb, float(ubo.u.z) / 255.0);
}
