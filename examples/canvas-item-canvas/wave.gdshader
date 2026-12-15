shader_type canvas_item;
render_mode unshaded;

uniform float phase : hint_range(0.0, 1.0) = 0.0;
uniform vec3 tint = vec3(1.0, 1.0, 1.0);
global uniform float canvas_gain;

void vertex() {
    VERTEX.x += phase * 4.0;
}

void fragment() {
    vec4 texel = texture(TEXTURE, UV);
    vec3 uv_tint = vec3(UV.x, UV.y, SCREEN_UV.x);
    COLOR.rgb = mix(COLOR.rgb * tint, texel.bgr * uv_tint, phase);
    COLOR.rgb *= canvas_gain;
    COLOR.a *= step(0.08, UV.x);
}
