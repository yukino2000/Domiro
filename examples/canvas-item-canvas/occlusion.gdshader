shader_type canvas_item;

uniform float shadow_offset = 0.0;
uniform bool sdf_view = false;
uniform bool vertex_cookie = false;

void vertex() {
    COLOR.g = float(VERTEX_ID) / 8.0;
    COLOR.b = float(INSTANCE_ID) + INSTANCE_CUSTOM.x + CUSTOM0.x + CUSTOM1.x;
}

void fragment() {
    if (sdf_view) {
        vec2 p = FRAGCOORD.xy * 0.5;
        float d = texture_sdf(p);
        vec2 n = texture_sdf_normal(p);
        vec2 round_trip = sdf_to_screen_uv(screen_uv_to_sdf(SCREEN_UV));
        COLOR = d < 0.0 ? vec4(0.8, 0.1, 0.1, 1.0) : vec4(0.1, 0.2 + 0.2 * abs(n.x), 0.8, 1.0);
        COLOR.g += length(round_trip - SCREEN_UV);
    } else {
        COLOR = vec4(0.1, 0.1 + COLOR.g * 0.1, 0.1 + COLOR.b, 1.0);
        SHADOW_VERTEX.y += shadow_offset;
        if (vertex_cookie) { VERTEX.x += 28.0; }
    }
    COLOR.r += REGION_RECT.x;
}

void light() {
    LIGHT = vec4(LIGHT_COLOR.rgb, LIGHT_COLOR.a);
    if (!LIGHT_IS_DIRECTIONAL) { LIGHT.g += LIGHT_POSITION.x * 0.003; }
    SHADOW_MODULATE = vec4(0.0, 1.0, 0.0, 1.0);
}
