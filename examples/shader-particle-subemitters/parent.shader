shader_type particles;
uniform bool expects_link = false;

mat4 contact_payload(vec3 position) {
    mat4 payload = mat4(2.0);
    payload[3] = vec4(position, 1.0);
    return payload;
}

void start() {
    TRANSFORM = EMISSION_TRANSFORM;
    VELOCITY = vec3(0.30, 0.0, 0.0);
    mat4 payload = mat4(vec4(0.0, 2.0, 0.0, 0.0), vec4(-1.0, 0.0, 0.0, 0.0),
            vec4(0.0, 0.0, 1.0, 0.0), vec4(1.3, 0.72, 0.0, 1.0));
    bool accepted = emit_subparticle(payload, vec3(8.0), vec4(1.0, 0.0, 1.0, 1.0), vec4(9.0),
            FLAG_EMIT_ROT_SCALE | FLAG_EMIT_COLOR);
    COLOR = accepted == expects_link ? vec4(0.0, 0.0, 1.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
}

void process() {
    uint flags = FLAG_EMIT_POSITION | FLAG_EMIT_VELOCITY | FLAG_EMIT_CUSTOM;
    vec4 red = vec4(1.0, 0.0, 0.0, 1.0);
    vec3 velocity = vec3(0.6, 0.0, 0.0);
    vec4 custom = vec4(0.75);
    if (COLLIDED && CUSTOM.x == 0.0) {
        bool accepted = emit_subparticle(contact_payload(vec3(0.0, 0.60, 0.0)), velocity, red, custom, flags);
        bool overflow = emit_subparticle(contact_payload(vec3(1.25, 0.10, 0.0)), velocity, red, custom, flags);
        bool good = accepted == expects_link && !overflow && COLOR.b == 1.0;
        COLOR = good ? (expects_link ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(0.0, 0.0, 1.0, 1.0)) : vec4(1.0, 0.0, 0.0, 1.0);
        VELOCITY = COLLISION_NORMAL * 0.30;
        CUSTOM.x = 1.0;
    } else if (CUSTOM.x == 1.0) {
        // The newly reset queue accepts this; the still-live child slot cannot consume it.
        bool accepted = emit_subparticle(contact_payload(vec3(1.25, 0.10, 0.0)), velocity, red, custom, flags);
        if (expects_link) COLOR = accepted && COLOR.g == 1.0 ? vec4(1.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
        else if (accepted) COLOR = vec4(1.0, 0.0, 0.0, 1.0);
        CUSTOM.x = 2.0;
    }
}
