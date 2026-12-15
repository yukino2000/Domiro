shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() {
    ALBEDO = MODEL_MATRIX[3].x < -0.5 ? vec3(0.0, 1.0, 1.0) : vec3(1.0, 0.0, 1.0);
}
