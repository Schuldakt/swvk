#version 450
layout(triangles, equal_spacing, ccw) in;
layout(location = 0) in vec4 color[];
layout(location = 1) patch in vec4 inPatch[2];
layout(location = 3) patch in float inFactor;
layout(location = 0) out vec4 outColor;
void main() { outColor = color[0] * gl_TessCoord.x + color[1] * inPatch[1] + color[2] * inFactor; gl_Position = gl_in[0].gl_Position + inPatch[0]; }
