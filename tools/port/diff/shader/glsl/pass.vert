#version 450
#extension GL_ARB_shader_viewport_layer_array : require
layout(location = 0) in vec4 inPos;
layout(location = 1) in vec3 inExtra;
layout(location = 0) out vec4 color;
layout(location = 1) out vec3 extra;
void main() { gl_Position = inPos; color = inPos.yxwz; extra = inExtra; gl_Layer = gl_InstanceIndex; gl_ViewportIndex = 1; }
