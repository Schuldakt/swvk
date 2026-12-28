#version 450
#extension GL_ARB_shader_stencil_export : require
#extension GL_ARB_sparse_texture2 : require
layout(location = 0) in vec4 a;
layout(set = 0, binding = 1) uniform sampler2D image;
layout(location = 0) out vec4 o0;
void main() { vec4 t; int code = sparseTextureARB(image, a.xy, t); gl_FragStencilRefARB = code; o0 = sparseTexelsResidentARB(code) ? t : a; }
