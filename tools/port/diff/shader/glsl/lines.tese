#version 450
layout(isolines, point_mode) in;
layout(location = 0) in vec4 color[];
layout(location = 0) out vec4 outColor;
void main() { outColor = mix(color[0], color[1], gl_TessCoord.x); gl_Position = gl_in[0].gl_Position; }
