shader_type spatial;
render_mode cull_disabled, ambient_light_disabled;

uniform float gain = 0.5;

float wrapped_cosine(vec3 normal, vec3 incident) {
    return max(dot(normal, incident), 0.0);
}

void fragment() {
    ALBEDO = vec3(0.5, 0.4, 0.25);
    EMISSION = vec3(0.02, 0.01, 0.04);
    ROUGHNESS = 0.5;
    METALLIC = 0.25;
    SPECULAR = 0.8;
}

void light() {
    if (LIGHT_IS_DIRECTIONAL) {
        float facing = wrapped_cosine(NORMAL, LIGHT);
        // The second light reads the first light's output, then replaces it.
        float lateral = max(LIGHT.x, 0.0);
        DIFFUSE_LIGHT = DIFFUSE_LIGHT * 0.5 + ATTENUATION *
            (LIGHT_COLOR * ((gain * facing + 0.1 * lateral) / PI) + vec3(0.005));
        // This chromatic highlight deliberately differs from default Schlick GGX.
        float view_term = max(dot(NORMAL, VIEW), 0.0);
        SPECULAR_LIGHT += LIGHT_COLOR.bgr * (ALBEDO.r * ROUGHNESS * METALLIC *
                                             SPECULAR_AMOUNT * ATTENUATION * view_term / PI);
    }
}
