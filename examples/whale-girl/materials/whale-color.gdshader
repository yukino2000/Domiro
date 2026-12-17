shader_type spatial;
render_mode unshaded, cull_disabled;

#include "whale_pose.gdshaderinc"

void fragment() {
    ALBEDO = evening(COLOR.rgb, NORMAL, VIEW);
}
