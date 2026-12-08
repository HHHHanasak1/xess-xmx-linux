#version 450
/* submittest (tests/submittest.c): one triangle over the whole target, its colour from the vertex buffer */
layout(location = 0) in vec4 colour;
layout(location = 0) out vec4 c;

void main()
{
   c = colour;
   gl_Position = vec4(vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0, 0.0, 1.0);
}
