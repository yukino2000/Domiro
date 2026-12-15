shader_type spatial;
render_mode particle_trails, unshaded, cull_back;
varying float age;
void vertex() {
    age = UV.y;
    float a = (1.0 - age) * PI * 0.5;
    float side = VERTEX.x * mix(1.0, 0.42, age);
    VERTEX.xz = vec2(cos(a), sin(a)) * side;
}
void fragment() { ALBEDO = vec3(1.0, 0.30 + age * 0.15, 0.0); }
