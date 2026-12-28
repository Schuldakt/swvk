#version 450
layout(location = 0) in vec4 a;
layout(location = 1) flat in uvec4 b;
layout(location = 2) centroid in vec2 c;
layout(location = 3) noperspective in vec3 d;
layout(location = 4) sample in float e;
layout(location = 5) noperspective centroid in vec4 f;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec3 o1;
layout(location = 2) out vec2 o2;
layout(location = 3) out float o3;
layout(location = 4) out uvec4 o4;
layout(location = 5) out ivec2 o5;
layout(location = 7) out uint o7;
float extra(float x) { if (x > 1.0) return x * 0.5; return x; }
void main() {
  o0 = a * extra(e); o1 = d + f.xyz; o2 = c; o3 = e + f.w; o4 = b; o5 = ivec2(b.xy); o7 = b.z;
  gl_SampleMask[0] = int(b.w);
  if (a.x < 0.0) discard;
}
