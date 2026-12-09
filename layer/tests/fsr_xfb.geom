#version 450
/* test_fsr: a geometry shader with transform feedback (the Xfb execution mode) */
layout(points) in;
layout(points, max_vertices = 1) out;
layout(xfb_buffer = 0, xfb_offset = 0, location = 0) out vec4 o;
void main()
{
   o = vec4(1.0);
   gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
   EmitVertex();
}
