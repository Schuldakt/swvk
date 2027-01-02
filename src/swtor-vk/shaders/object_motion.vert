#version 460

// An object of the scene with the matrices of two frames, for the motion of each of its pixels. See
// object_motion.hxx.

layout(constant_id = 0) const bool IS_SKINNED = false;

layout(location = 0) in vec3 i_position;
layout(location = 1) in vec4 i_weights;
layout(location = 2) in vec4 i_bones;

// Rows that are only valid for this frame, or also for the next one
layout(binding = 0, std430) readonly buffer current_t { vec4 current_rows[]; };
layout(binding = 1, std430) readonly buffer previous_t { vec4 previous_rows[]; };

layout(push_constant) uniform object_args_t {
  uint  current_matrix;
  uint  previous_matrix;
  uint  current_bones;
  uint  previous_bones;
} args;

// Previous position minus the current one in clip space. Exactly zero if nothing has moved.
layout(location = 0) out vec3 o_delta;

const uint BONE_COUNT = 100u;

vec3 rotate(vec4 q, vec3 pos) {
  vec3 a = q.xxy * q.zyz + q.www * q.yzx;
  vec3 b = q.xyx * q.yzz - q.www * q.zxy;
  vec3 c = 1.0f - 2.0f * (q.zzy * q.zzy + q.yxx * q.yxx);
  return 2.0f * a * pos.zxy + c * pos + 2.0f * b * pos.yzx;
}

void main() {
  vec4 current  = vec4(i_position, 1.0f);
  vec4 previous = current;

  if (IS_SKINNED) {
    // The shaders of the game scale both like this, and round to the nearest bone
    vec4  weights = i_weights * 1.00000763f;
    uvec4 bones   = min(uvec4(roundEven(i_bones * 255.001953f)), uvec4(BONE_COUNT - 1u));

    current.xyz  = vec3(0.0f);
    previous.xyz = vec3(0.0f);

    for (uint i = 0u; i < 4u; i++) {
      uint now    = args.current_bones + bones[i];
      uint before = args.previous_bones + bones[i];

      current.xyz  += weights[i] * (rotate(current_rows[now], i_position)
                      + current_rows[now + BONE_COUNT].xyz);
      previous.xyz += weights[i] * (rotate(previous_rows[before], i_position)
                      + previous_rows[before + BONE_COUNT].xyz);
    }
  }

  vec4 clip;
  vec4 clip_before;

  for (uint i = 0u; i < 4u; i++) {
    clip[i]        = dot(current, current_rows[args.current_matrix + i]);
    clip_before[i] = dot(previous, current_rows[args.previous_matrix + i]);
  }

  o_delta     = clip_before.xyw - clip.xyw;
  gl_Position = clip;
}
