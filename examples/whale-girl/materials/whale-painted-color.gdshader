shader_type spatial;
render_mode unshaded, cull_disabled;

#include "whale_pose.gdshaderinc"

uniform sampler2D painted : source_color, filter_linear_mipmap, repeat_disable;

void fragment() {
    ALBEDO = evening(texture(painted, UV).rgb * COLOR.rgb, NORMAL, VIEW);
}
