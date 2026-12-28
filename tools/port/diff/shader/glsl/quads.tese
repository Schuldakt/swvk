#version 450
layout(quads, fractional_odd_spacing) in;
layout(location = 0) in vec4 color[];
layout(location = 0) out vec4 outColor;
void main() { outColor = mix(color[0], color[3], gl_TessCoord.x); gl_Position = mix(gl_in[1].gl_Position, gl_in[2].gl_Position, gl_TessCoord.y); }
