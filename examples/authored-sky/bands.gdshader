shader_type sky;
render_mode use_half_res_pass, use_quarter_res_pass;
uniform float level : hint_range(0.0, 1.0) = 0.12;
global uniform float radiance_gain;

void sky() {
    if (AT_QUARTER_RES_PASS) {
        COLOR = vec3(0.0);
        ALPHA = AT_CUBEMAP_PASS ? 0.25 : 0.625;
    } else if (AT_HALF_RES_PASS) {
        COLOR = AT_CUBEMAP_PASS
            ? vec3(QUARTER_RES_COLOR.a * 0.4, 0.0, 0.0)
            : vec3(0.0, QUARTER_RES_COLOR.a * 0.5, 0.0);
    } else if (AT_CUBEMAP_PASS) {
        COLOR = vec3(0.3 + EYEDIR.x * radiance_gain + HALF_RES_COLOR.r, 0.0, 0.0);
    } else {
        float directional = texture(RADIANCE, EYEDIR).r;
        float low_mip = textureLod(RADIANCE, EYEDIR, 8.0).r;
        COLOR = vec3(mix(directional, low_mip, 0.2), HALF_RES_COLOR.g, level);
    }
}
