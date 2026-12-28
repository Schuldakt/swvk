#version 450
layout(location = 0) in vec4 a;
layout(location = 3) in vec2 uv;
layout(location = 0) out vec4 o0;
layout(set = 0, binding = 4) uniform texture2D images[4];
layout(set = 0, binding = 9) uniform texture3D volume;
layout(set = 2, binding = 0) uniform sampler samplers[16];
layout(set = 3, binding = 1, std140) uniform Spec { uint mode; uint count; float ref; int level; uint flags; } spec;
layout(set = 1, binding = 2, std430) readonly buffer Data { vec4 values[]; } data;
layout(push_constant) uniform Push { layout(offset = 0) vec4 color; layout(offset = 128) uint smp; uint other; } push;
layout(constant_id = 5) const uint kFixed = 3;
void main() {
  vec4 r = a * push.color;
  for (uint i = 0; i < spec.count; i++) r += texture(sampler2D(images[i & 3], samplers[push.smp & 15]), uv, float(spec.level));
  if (spec.mode == 2u) r += texture(sampler3D(volume, samplers[push.other & 15]), vec3(uv, spec.ref)) * data.values[spec.flags & 7u];
  o0 = r * float(kFixed + spec.mode);
}
