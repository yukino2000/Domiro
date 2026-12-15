shader_type particles;

void start() {
    TRANSFORM = EMISSION_TRANSFORM;
    COLOR = vec4(1.0);
}

void process() {
    if (TIME + 1.5 * DELTA >= LIFETIME) {
        mat4 payload = mat4(1.0);
        payload[3] = vec4(0.90, 0.47, 0.0, 1.0);
        if (!emit_subparticle(payload, vec3(0.0), vec4(0.0, 1.0, 0.0, 1.0), vec4(0.0),
                FLAG_EMIT_POSITION | FLAG_EMIT_COLOR)) {
            COLOR = vec4(1.0, 0.0, 0.0, 1.0);
        }
    }
}
