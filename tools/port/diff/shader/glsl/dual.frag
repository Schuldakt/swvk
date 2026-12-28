#version 450
layout(location = 0) in vec4 a;
layout(location = 1) in vec4 b;
layout(location = 0, index = 0) out vec4 o0;
layout(location = 1, index = 0) out vec4 o1;
void main() { o0 = a; o1 = b; gl_FragDepth = a.x; }
