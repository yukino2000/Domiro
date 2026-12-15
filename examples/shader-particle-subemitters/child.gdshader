shader_type particles;

void start() {
    if (RESTART_POSITION) {
        bool good = !RESTART_ROT_SCALE && RESTART_VELOCITY && !RESTART_COLOR && RESTART_CUSTOM &&
                TRANSFORM[3] == vec4(0.0, 0.0, 0.0, 1.0) && TRANSFORM[0] == vec4(0.0, 2.0, 0.0, 0.0) &&
                TRANSFORM[1] == vec4(-1.0, 0.0, 0.0, 0.0) && VELOCITY == vec3(0.0) &&
                CUSTOM == vec4(0.0) && COLOR == vec4(1.0, 0.0, 1.0, 1.0);
        TRANSFORM[3] = EMISSION_TRANSFORM[3];
        if (!good) COLOR = vec4(1.0, 0.0, 0.0, 1.0);
    } else {
        bool good = RESTART_ROT_SCALE && !RESTART_VELOCITY && RESTART_COLOR && !RESTART_CUSTOM &&
                TRANSFORM[3] == vec4(0.0, 0.60, 0.0, 1.0) && TRANSFORM[0] == vec4(1.0, 0.0, 0.0, 0.0) &&
                TRANSFORM[1] == vec4(0.0, 1.0, 0.0, 0.0) && TRANSFORM[2] == vec4(0.0, 0.0, 1.0, 0.0) &&
                VELOCITY == vec3(0.6, 0.0, 0.0) && COLOR == vec4(1.0) && CUSTOM == vec4(0.75);
        mat4 payload = mat4(1.0);
        payload[3] = vec4(0.30, 0.35, 0.0, 1.0);
        if (good) good = emit_subparticle(payload, vec3(0.0), vec4(0.0, 1.0, 0.0, 1.0), vec4(0.0),
                FLAG_EMIT_POSITION | FLAG_EMIT_COLOR);
        COLOR = good ? vec4(0.0, 1.0, 1.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
    }
}
