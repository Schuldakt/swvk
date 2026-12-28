#version 450
layout(triangles_adjacency) in;
layout(triangle_strip, max_vertices = 6) out;
layout(location = 0) in vec4 color[];
layout(location = 1) in vec2 coord[];
layout(location = 2) flat in uint id[];
layout(location = 3) in float weights[][2];
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec2 outCoord;
layout(location = 2) flat out uint outId;
void main() {
  for (int i = 0; i < 6; i++) { gl_Position = gl_in[i].gl_Position; outColor = color[i] * weights[i][1]; outCoord = coord[i]; outId = id[i]; gl_Layer = i; EmitVertex(); }
  gl_Position = gl_in[6 - 1].gl_Position + gl_in[0].gl_Position; outColor = color[6 - 1]; outCoord = vec2(coord[6 / 2].x, weights[6 - 1][0]); outId = id[6 - 1]; gl_ViewportIndex = int(id[0]); EmitVertex();
  EndPrimitive();
}
