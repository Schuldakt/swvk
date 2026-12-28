#version 450
layout(location = 0) in vec4 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in ivec2 inIndex;
layout(location = 3) in float inScale;
layout(location = 4) in vec4 inColors[3];
layout(location = 8) in uint inBits;
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec2 outCoord;
layout(location = 1, component = 2) out float outFog;
layout(location = 2) out float outArray[2];
layout(push_constant) uniform Push { vec4 scale; layout(offset = 64) uint index; float bias; vec2 pad; } push;
layout(set = 1, binding = 3, std140) uniform Consts { mat4 mvp; vec4 tint; } consts;
void main() {
  outColor = inColors[inIndex.x & 1] * consts.tint + inColors[2].wzyx;
  outColor.y += inPos[inBits & 3u] * push.bias;
  outCoord = inNormal.xy * inScale;
  outFog = float(inIndex.y);
  outArray[0] = inNormal.z; outArray[1] = float(inBits);
  gl_Position = consts.mvp * (inPos * push.scale);
  gl_ClipDistance[0] = inPos.x; gl_ClipDistance[1] = inPos.y;
}
