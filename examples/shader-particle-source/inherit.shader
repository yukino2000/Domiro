shader_type particles;
uniform float inheritance = 0.0;
uniform bool stationary = false;
void start() {
    TRANSFORM = EMISSION_TRANSFORM;
    TRANSFORM[3].y += float(INDEX) * 0.075;
    float expected = (stationary || INDEX == 0u || INDEX == 2u) ? 0.0 : (INDEX == 1u ? 1.8 : -1.8);
    CUSTOM.x = float(abs(EMITTER_VELOCITY.x - expected) < 0.02 &&
                     length(EMITTER_VELOCITY.yz) < 0.001 && abs(EMISSION_TRANSFORM[0].x - 1.125) < 0.001);
    VELOCITY = inheritance * EMITTER_VELOCITY;
}
void process() {
    float sourceX = EMITTER_VELOCITY.x;
    COLOR = CUSTOM.x < 0.5 ? vec4(1.0,1.0,0.0,1.0) : sourceX > 1.7 ? vec4(1.0,0.0,0.0,1.0)
        : sourceX < -1.7 ? vec4(0.0,0.0,1.0,1.0) : abs(sourceX) < 0.02 ? vec4(0.0,1.0,0.0,1.0)
        : vec4(1.0,0.0,1.0,1.0);
}
