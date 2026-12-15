shader_type particles;

uniform vec3 expected_force = vec3(0.0);
uniform float birth_mass = 1.0;
uniform bool integrate = false;

void start() {
    TRANSFORM = EMISSION_TRANSFORM;
    MASS = birth_mass;
}

void process() {
    vec3 expected = expected_force * (RESTART ? birth_mass : 1.0);
    bool good = length(ATTRACTOR_FORCE - expected) < 0.0002;
    if (integrate) VELOCITY += ATTRACTOR_FORCE * DELTA;
    vec3 status = length(expected) > 0.0 ? (integrate ? vec3(0.0, 1.0, 1.0) : vec3(0.0, 1.0, 0.0)) : vec3(0.0, 0.0, 1.0);
    COLOR = vec4(good ? status : vec3(1.0, 0.0, 0.0), 1.0);
}
