#version 450
layout(triangles) in;
layout(points, max_vertices = 4) out;
layout(location = 0) in vec4 color[];
layout(location = 0, stream = 0) out vec4 a;
layout(location = 1, stream = 1) out vec4 b;
void main() { a = color[0]; gl_Position = color[1]; EmitStreamVertex(0); EndStreamPrimitive(0); b = color[2]; EmitStreamVertex(1); EndStreamPrimitive(1); }
