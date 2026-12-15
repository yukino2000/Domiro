shader_type spatial;
render_mode unshaded;

uniform bool show_red = false;
uniform int red_code = 16777216;
instance uniform bool show_green = true;
instance uniform int green_code = 16777216;
global uniform bool show_blue;
global uniform int blue_code;

float channel(int code) {
    if (code == 16777217) { return 1.0; }
    if (code == 16777216) { return 0.5; }
    if (code < -2147483647) { return 0.25; }
    return 0.0;
}

void fragment() {
    ALBEDO = vec3(show_red ? channel(red_code) : 0.0,
                  show_green ? channel(green_code) : 0.0,
                  show_blue ? channel(blue_code) : 0.0);
}
