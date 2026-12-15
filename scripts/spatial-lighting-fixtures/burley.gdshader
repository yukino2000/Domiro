shader_type spatial;
render_mode cull_disabled, ambient_light_disabled, diffuse_burley, specular_disabled;

void fragment() {
    ALBEDO = vec3(0.45, 0.30, 0.15);
    EMISSION = vec3(0.015, 0.025, 0.035);
    ROUGHNESS = 0.55;
    METALLIC = 0.20;
}
