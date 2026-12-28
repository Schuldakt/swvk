/// @file shader_hlsl.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief HLSL sources for shader_driver.cxx. A copy of
///        tests/dxbc-spirv/diff/driver_sm3_hlsl.hxx.
/// @version 0.1
/// @date 2026-12-25

struct Hlsl {
    const char *stage, *name, *source;
};

static const Hlsl kHlsl[] = {
  {"vs", "transform", R"(
float4x4 mvp; float4x3 world; float4 tint;
struct O { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; float3 n : TEXCOORD1; };
O main(float4 p : POSITION, float3 n : NORMAL, float2 t : TEXCOORD0, float4 c : COLOR0) {
  O o; o.p = mul(p, mvp); o.c = c * tint; o.t = t; o.n = normalize(mul(n, (float3x3)world)); return o; })"},
  {"vs", "skinning", R"(
float4x4 vp; float4x3 bones[20];
struct O { float4 p : POSITION; float3 n : TEXCOORD0; float f : FOG; float s : PSIZE; };
O main(float4 p : POSITION, float3 n : NORMAL, float4 w : BLENDWEIGHT, float4 i : BLENDINDICES) {
  O o; int4 b = i; float3 q = 0, m = 0;
  for (int k = 0; k < 4; k++) { q += mul(p, bones[b[k]]) * w[k]; m += mul(n, (float3x3)bones[b[k]]) * w[k]; }
  o.p = mul(float4(q, 1), vp); o.n = m; o.f = saturate(o.p.z / 100); o.s = 4 / o.p.w; return o; })"},
  {"vs", "lights", R"(
float4x4 mvp; float3 pos[8]; float4 col[8]; int count; bool specular; float shininess;
struct O { float4 p : POSITION; float4 c : COLOR0; float4 s : COLOR1; };
O main(float4 p : POSITION, float3 n : NORMAL) {
  O o; o.p = mul(p, mvp); float4 c = 0, s = 0;
  for (int i = 0; i < count; i++) {
    float3 l = normalize(pos[i] - p.xyz); float4 v = lit(dot(n, l), dot(n, normalize(l + float3(0,0,1))), shininess);
    c += v.y * col[i]; if (specular) s += v.z * col[i]; }
  o.c = c; o.s = s; return o; })"},
  {"vs", "sincos", R"(
float4 wave[4]; float time; float4x4 mvp;
struct O { float4 p : POSITION; float4 t : TEXCOORD0; };
O main(float4 p : POSITION) {
  O o; float s, c; sincos(time * wave[0].x + p.x, s, c); p.y += s * wave[1].x + c * wave[2].y;
  p.z += pow(abs(p.x), 3.5) + exp2(p.y) - log2(abs(p.z) + 1) + frac(p.w);
  o.p = mul(mvp, p); o.t = float4(cross(p.xyz, wave[3].xyz), rcp(p.w)); return o; })"},
  {"vs", "vertex texture", R"(
sampler2D height; float4x4 mvp;
struct O { float4 p : POSITION; float2 t : TEXCOORD0; };
O main(float4 p : POSITION, float2 t : TEXCOORD0) {
  O o; p.y += tex2Dlod(height, float4(t, 0, 2)).x; o.p = mul(p, mvp); o.t = t; return o; })"},
  {"vs", "dynamic io", R"(
float4x4 mvp; int which;
struct O { float4 p : POSITION; float4 t[6] : TEXCOORD0; };
O main(float4 p : POSITION, float4 v[6] : TEXCOORD0) {
  O o; o.p = mul(p, mvp); for (int i = 0; i < 6; i++) o.t[i] = v[5 - i]; o.t[2] = v[which]; return o; })"},
  {"vs", "constants", R"(
bool flags[4]; int n[2]; float4 big[200]; float4x4 mvp; const static float4 table[4] = {{1,2,3,4},{5,6,7,8},{9,1,2,3},{4,5,6,7}};
struct O { float4 p : POSITION; float4 c : COLOR0; };
O main(float4 p : POSITION, float i : BLENDINDICES) {
  O o; o.p = mul(p, mvp); float4 c = big[(int)i] + table[(int)p.w];
  if (flags[1]) c *= 2; if (!flags[2]) c.x = 0; [loop] for (int k = 0; k < n[1]; k++) c = c * big[k + 7] + 0.5; o.c = c; return o; })"},
  {"ps", "textured", R"(
sampler2D diffuse; float4 tint;
float4 main(float2 t : TEXCOORD0, float4 c : COLOR0) : COLOR { return tex2D(diffuse, t) * c * tint; })"},
  {"ps", "normal mapping", R"(
sampler2D diffuse; sampler2D normals; samplerCUBE env; float4 ambient; float power;
float4 main(float2 t : TEXCOORD0, float3 l : TEXCOORD1, float3 v : TEXCOORD2) : COLOR {
  float3 n = normalize(tex2D(normals, t).xyz * 2 - 1); float3 h = normalize(normalize(l) + normalize(v));
  float d = saturate(dot(n, l)), s = pow(saturate(dot(n, h)), power);
  float4 c = tex2D(diffuse, t); clip(c.a - 0.5);
  return float4(c.rgb * (ambient.rgb + d) + s * texCUBE(env, reflect(-v, n)).rgb, c.a); })"},
  {"ps", "projection and bias", R"(
sampler2D shadow; sampler3D volume; sampler2D detail;
float4 main(float4 s : TEXCOORD0, float3 u : TEXCOORD1, float2 t : TEXCOORD2) : COLOR {
  return tex2Dproj(shadow, s) + tex3D(volume, u) * tex2Dbias(detail, float4(t, 0, -1.5)); })"},
  {"ps", "gradients", R"(
sampler2D a; sampler2D b; float2 size;
float4 main(float2 t : TEXCOORD0) : COLOR {
  float2 dx = ddx(t), dy = ddy(t); float4 c = tex2Dgrad(a, t, dx * 2, dy * 2);
  [branch] if (dot(dx, dx) > 0.1) c += tex2Dlod(b, float4(t, 0, 0)); return c + fwidth(t.x) * float4(size, 0, 1); })"},
  {"ps", "loop", R"(
sampler2D tex; int count; float4 off[16]; bool gray;
float4 main(float2 t : TEXCOORD0) : COLOR {
  float4 c = 0; for (int i = 0; i < count; i++) { float4 s = tex2Dlod(tex, float4(t + i * 0.01, 0, 0)); if (s.a < 0.1) break; c += s; }
  if (gray) c = dot(c.rgb, float3(0.3, 0.59, 0.11)); return c; })"},
  {"ps", "face and position", R"(
float4 front; float4 back;
float4 main(float4 p : VPOS, float f : VFACE) : COLOR { return (f > 0 ? front : back) * frac(p.x * 0.5) + p.yyyy; })"},
  {"ps", "several outputs", R"(
sampler2D tex; float far;
struct O { float4 a : COLOR0; float4 b : COLOR1; float4 c : COLOR2; float d : DEPTH; };
O main(float2 t : TEXCOORD0, float3 n : TEXCOORD1, float z : TEXCOORD2) {
  O o; o.a = tex2D(tex, t); o.b = float4(n * 0.5 + 0.5, 1); o.c = z; o.d = z / far; return o; })"},
  {"ps", "partial precision", R"(
sampler2D tex; half4 tint; half k;
half4 main(half2 t : TEXCOORD0, half4 c : COLOR0, half4 d : COLOR1) : COLOR {
  half4 s = tex2D(tex, t); s.rgb = lerp(s.rgb, tint.rgb, k); return saturate(s * c + d) * (s.a >= 0.5h ? 1 : 2); })"},
  {"ps", "math", R"(
float4 a; float4 b; float4 k;
float4 main(float4 t : TEXCOORD0, float4 u : TEXCOORD1) : COLOR {
  float4 r = min(t, a) * max(u, b) + abs(t - u); r.x += sin(t.x) * cos(u.y); r.y = exp(t.y) + log(abs(u.x));
  r.z = sqrt(abs(t.z)) + rsqrt(abs(u.z) + 1); r.w = atan2(t.x, u.w) + fmod(t.w, k.x);
  r.xyz += cross(t.xyz, u.xyz) + refract(t.xyz, u.xyz, k.y); r = step(k, r) * r + sign(t); return r; })"},
  {"ps", "dynamic input", R"(
int which;
float4 main(float4 v[6] : TEXCOORD0) : COLOR { float4 c = 0; [loop] for (int i = 0; i < which; i++) c += v[i]; return c; })"},
  {"ps", "terrain", R"(
sampler2D w; sampler2D l0; sampler2D l1; sampler2D l2; sampler2D l3; float4 scale; float4 fog; float3 sun;
float4 main(float4 t : TEXCOORD0, float3 n : TEXCOORD1, float d : TEXCOORD2) : COLOR {
  float4 k = tex2D(w, t.zw); k /= dot(k, 1); float4 c = 0;
  if (k.x > 0) c += tex2Dgrad(l0, t.xy * scale.x, ddx(t.xy), ddy(t.xy)) * k.x; c += tex2D(l1, t.xy * scale.y) * k.y;
  c += tex2D(l2, t.xy * scale.z) * k.z + tex2D(l3, t.xy * scale.w) * k.w; c.rgb *= saturate(dot(normalize(n), sun));
  return float4(lerp(c.rgb, fog.rgb, saturate(exp(-d * fog.w))), 1); })"},
};
