#version 450
layout(location=0) out vec2 domiro_blit_uv;
void main() {
    domiro_blit_uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(domiro_blit_uv * 2.0 - 1.0, 1.0, 1.0);
}
