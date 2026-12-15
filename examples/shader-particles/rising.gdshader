shader_type particles;
uniform vec3 tint = vec3(1.0, 0.0, 0.0);

void start() {
    if (RESTART_POSITION) {
        TRANSFORM = EMISSION_TRANSFORM;
        TRANSFORM[3].x += float(INDEX) * 0.36;
    }
    VELOCITY = vec3(0.0, 1.0, 0.0);
    CUSTOM.x = float(NUMBER);
    USERDATA1.x = 0.0;
}

void process() {
    if (!RESTART) {
        USERDATA1.x += DELTA;
    }
    COLOR = vec4(tint, 0.75 + 0.25 * min(USERDATA1.x + fract(CUSTOM.x), 1.0));
}
