shader_type particles;
render_mode keep_data;
void start() {
    TRANSFORM = EMISSION_TRANSFORM;
    bool persisted = NUMBER == 0u || (USERDATA1 == vec4(1.0) && USERDATA2 == vec4(2.0) && USERDATA3 == vec4(3.0) &&
            USERDATA4 == vec4(4.0) && USERDATA5 == vec4(5.0) && USERDATA6 == vec4(6.0) && CUSTOM.y == 8.0);
    bool data = AMOUNT_RATIO == 0.5 && INTERPOLATE_TO_END == 0.25 && INDEX == 0u && EMITTER_VELOCITY == vec3(0.0);
    COLOR = (persisted && data) ? (NUMBER == 0u ? vec4(0.0, 0.0, 1.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0)) : vec4(1.0, 0.0, 0.0, 1.0);
    USERDATA1 = vec4(1.0); USERDATA2 = vec4(2.0); USERDATA3 = vec4(3.0);
    USERDATA4 = vec4(4.0); USERDATA5 = vec4(5.0); USERDATA6 = vec4(6.0); CUSTOM.y = 8.0;
}
void process() {
    if (NUMBER == 0u && TIME >= 0.4 && TIME <= 0.55 && COLOR.b == 1.0) COLOR = vec4(0.0, 1.0, 1.0, 1.0);
}
