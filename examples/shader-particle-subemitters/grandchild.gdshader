shader_type particles;

void start() {
    if (RESTART_POSITION || !RESTART_ROT_SCALE || !RESTART_VELOCITY || RESTART_COLOR || !RESTART_CUSTOM ||
            COLOR != vec4(0.0, 1.0, 0.0, 1.0)) {
        COLOR = vec4(1.0, 0.0, 0.0, 1.0);
    }
}
