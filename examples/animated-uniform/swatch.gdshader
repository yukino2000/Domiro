shader_type spatial;
render_mode unshaded;

uniform vec3 tint = vec3(0.0, 0.0, 1.0);
instance uniform float level = 1.0;

void fragment() {
    ALBEDO = tint * level;
}
