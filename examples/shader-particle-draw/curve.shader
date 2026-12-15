shader_type particles;
uniform vec3 tint = vec3(0.0, 1.0, 0.0);
void start() { TRANSFORM = EMISSION_TRANSFORM; CUSTOM.x = 0.0; COLOR = vec4(tint, 1.0); }
void process() {
    if (!RESTART) CUSTOM.x += DELTA;
    float t = CUSTOM.x;
    TRANSFORM[3].xy = EMISSION_TRANSFORM[3].xy + vec2(t * 1.35, t * t * 1.60);
}
