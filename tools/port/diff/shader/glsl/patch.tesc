#version 450
layout(vertices = 3) out;
layout(location = 0) in vec4 color[];
layout(location = 1) in vec3 extra[];
layout(location = 0) out vec4 outColor[];
layout(location = 1) patch out vec4 outPatch[2];
layout(location = 3) patch out float outFactor;
void main() {
  outColor[gl_InvocationID] = color[gl_InvocationID] + vec4(extra[gl_InvocationID], extra[0].x);
  gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
  gl_TessLevelOuter[0] = 2.0; gl_TessLevelOuter[1] = 3.0; gl_TessLevelOuter[2] = 4.0; gl_TessLevelInner[0] = 5.0;
  outPatch[0] = color[0]; outPatch[1] = color[1]; outFactor = extra[1].y;
}
