shader_type canvas_item;
render_mode unshaded;

// Atlas column: normal / hover / selected. Row: rotate / move.
uniform vec2 tab = vec2(0.0);

void fragment() {
    COLOR = texture(TEXTURE, (UV + tab) / vec2(3.0, 2.0));
}
