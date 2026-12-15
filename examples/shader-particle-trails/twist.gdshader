shader_type spatial;
render_mode particle_trails, unshaded, cull_disabled;
varying float age;
void vertex() {
    age = UV.y;
    float a = (1.0 - age) * PI * 0.5;
    float side = VERTEX.x * mix(1.0, 0.42, age);
    VERTEX.xz = vec2(cos(a), sin(a)) * side;
}
void fragment() { ALBEDO = vec3(0.0, 0.75 + age * 0.25, 1.0); }
