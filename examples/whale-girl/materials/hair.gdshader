shader_type spatial;
render_mode ambient_light_disabled, cull_disabled;

#include "whale_pose.gdshaderinc"

uniform sampler2D painted : source_color, filter_linear_mipmap, repeat_disable;
uniform sampler2D halo : filter_linear_mipmap, repeat_enable;
varying float ring;

void fragment() {
    vec3 color = texture(painted, UV).rgb;
    // The glTF atlas already includes a static highlight. Restore its blue
    // substrate only in the crown band; keep the pale gradient at the tips.
    float crown = 1.0 - smoothstep(0.34, 0.40, UV2.y);
    vec3 base = vec3(0.179, 0.416, 0.718);
    vec3 clean = min(color, base);
    EMISSION = evening(mix(color, clean, crown), NORMAL, VIEW);
    ALBEDO = vec3(1.0);
    ring = texture(halo, UV2).r;
}

void light() {
    vec3 front = NORMAL * (dot(NORMAL, VIEW) < 0.0 ? -1.0 : 1.0);
    float incidence = max(0.0, dot(front, LIGHT));
    float sheen = smoothstep(0.03, 0.76, incidence);
    float ribbon = smoothstep(0.12, 0.91, dot(front, normalize(VIEW + LIGHT * 0.85)));
    vec3 strength = LIGHT_COLOR * (ATTENUATION / 3.14159265);
    DIFFUSE_LIGHT += vec3(0.38, 0.37, 0.27) * strength * ring * sheen * (0.55 + 0.45 * ribbon);
}
