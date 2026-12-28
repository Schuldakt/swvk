#version 450

#extension GL_GOOGLE_include_directive : enable

#include "present_common.glsl"

layout(location = 0) in  vec2 i_coord;
layout(location = 0) out vec4 o_color;

void main() {
  vec2 coord = vec2(src_offset) + vec2(src_extent) * i_coord;
  vec2 delta = vec2(dFdx(coord.x), dFdy(coord.y));

  // Map pixel rectangle to source image. If it is entirely contained within one
  // source pixel, just sample that pixel, otherwise do a linear interpolation.
  // For even scaling factors, this is essentially integer scaling. When scaling
  // down, the rectangle is limited to the size of one source pixel, which is a
  // regular linear filter. It never leaves the source rectangle.
  vec2 half_size = 0.5f * min(delta, vec2(1.0f));

  vec2 center = clamp(coord, vec2(src_offset) + half_size,
    vec2(src_offset + src_extent) - half_size);

  vec2 lo = center - half_size;
  vec2 hi = center + half_size;

  ivec2 i_coord = ivec2(lo);
  vec2  f_coord = mix((hi - floor(hi)) / (hi - lo), vec2(0.0), equal(floor(lo), floor(hi)));

  // Manually interpolate in the correct color space
  o_color = mix(mix(input_to_sc_rgb(texelFetch(s_image, i_coord + ivec2(0, 0), 0)),
                    input_to_sc_rgb(texelFetch(s_image, i_coord + ivec2(1, 0), 0)), f_coord.x),
                mix(input_to_sc_rgb(texelFetch(s_image, i_coord + ivec2(0, 1), 0)),
                    input_to_sc_rgb(texelFetch(s_image, i_coord + ivec2(1, 1), 0)), f_coord.x),
                f_coord.y);

  o_color = composite_image(o_color);
  o_color = sc_rgb_to_output(o_color);
}
