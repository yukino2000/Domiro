shader_type canvas_item;
render_mode blend_mix;

uniform float gain = 0.5;
global uniform float canvas_gain;

void fragment() {
    COLOR = vec4(0.08, 0.12, 0.16, 1.0);
    LIGHT_VERTEX.z = 4.0;
}

void light() {
    if (LIGHT_IS_DIRECTIONAL) {
        LIGHT = vec4(LIGHT_COLOR.rgb * (0.4 + 0.6 * LIGHT_DIRECTION.x + COLOR.r) * gain * canvas_gain,
                    LIGHT_ENERGY);
    } else {
        vec3 to_source = normalize(LIGHT_POSITION - LIGHT_VERTEX);
        float agreement = max(0.0, dot(to_source, LIGHT_DIRECTION));
        LIGHT = vec4(LIGHT_COLOR.rgb * (0.25 + 0.75 * LIGHT_DIRECTION.z) * NORMAL.z *
                     agreement * gain * canvas_gain * LIGHT_ENERGY, LIGHT_COLOR.a);
    }
}
