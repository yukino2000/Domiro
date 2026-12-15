shader_type particles;
render_mode disable_force;

void start() {
    TRANSFORM = EMISSION_TRANSFORM;
}

void process() {
    bool good = length(ATTRACTOR_FORCE - vec3(2.0, 0.0, 0.0)) < 0.0002;
    VELOCITY += ATTRACTOR_FORCE * DELTA;
    COLOR = good ? vec4(1.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
}
