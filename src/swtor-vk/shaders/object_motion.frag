#version 460

#extension GL_EXT_samplerless_texture_functions : enable

// The motion of the pixels that show an object. Whether a pixel does is decided by the depth of the
// scene: what the game has cut out, covered or drawn elsewhere has another depth.

layout(location = 0) in vec3 i_delta;

layout(location = 0) out vec2 o_motion;

layout(binding = 2) uniform texture2D depth_buffer;

layout(push_constant) uniform object_args_t {
  layout(offset = 16)
  vec2  center;       // Middle of the picture in window coordinates, with the jitter
  vec2  half_extent;
  float tolerance;
  float slope_tolerance;
} args;

// Has to match kMaxMotion in motion_vectors.hxx
const float MAX_MOTION = 32768.0f;

// See motion_vectors.comp
vec2 round_to_half(vec2 value) {
  const int MANTISSA_BITS = 11;
  const int MIN_EXPONENT  = -24;

  ivec2 exponent;
  frexp(value, exponent);

  ivec2 unit = max(exponent - MANTISSA_BITS, ivec2(MIN_EXPONENT));
  return ldexp(roundEven(ldexp(value, -unit)), unit);
}

void main() {
  float slope = fwidth(gl_FragCoord.z);
  float depth = texelFetch(depth_buffer, ivec2(gl_FragCoord.xy), 0).r;

  if (abs(depth - gl_FragCoord.z) > args.tolerance + slope * args.slope_tolerance)
    discard;

  vec2  pos      = gl_FragCoord.xy - args.center;
  float w        = 1.0f / gl_FragCoord.w;
  float w_before = w + i_delta.z;

  // It was behind the camera
  if (w_before <= 0.0f)
    discard;

  vec2 motion = (vec2(i_delta.x, -i_delta.y) * args.half_extent - pos * i_delta.z) / w_before;
  o_motion = round_to_half(clamp(motion, vec2(-MAX_MOTION), vec2(MAX_MOTION)));
}
