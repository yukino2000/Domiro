shader_type particles;
render_mode collision_use_scale;

uniform vec3 expected_normal = vec3(1.0, 0.0, 0.0);
uniform float expected_depth = 0.02;
uniform vec3 basis_scale = vec3(1.0);
uniform bool moving = false;

void start() {
    TRANSFORM = EMISSION_TRANSFORM;
    TRANSFORM[0].xyz *= basis_scale.x;
    TRANSFORM[1].xyz *= basis_scale.y;
    TRANSFORM[2].xyz *= basis_scale.z;
    VELOCITY = moving ? vec3(0.30, 0.0, 0.0) : vec3(0.0);
}

void process() {
    if (COLLIDED) {
        bool expected = length(COLLISION_NORMAL - expected_normal) < 0.0002 &&
                abs(COLLISION_DEPTH - expected_depth) < 0.0002;
        COLOR = expected ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
        if (moving) {
            // This response is authored, not automatic: it leaves the collider on the next tick.
            VELOCITY = COLLISION_NORMAL * 0.30;
        }
    } else {
        bool clear = COLLISION_NORMAL == vec3(0.0) && COLLISION_DEPTH == 0.0;
        COLOR = clear ? vec4(0.0, 0.0, 1.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
    }
}
