shader_type sky;

bool inside_disc(vec3 eye_direction, vec3 light_direction, float diameter) {
    return diameter > 0.0 && dot(eye_direction, light_direction) >= cos(diameter * 0.5);
}

void sky() {
    COLOR = vec3(0.0);
    if (LIGHT0_ENABLED && inside_disc(EYEDIR, LIGHT0_DIRECTION, LIGHT0_SIZE)) {
        COLOR += LIGHT0_COLOR * LIGHT0_ENERGY;
    }
    if (LIGHT1_ENABLED && inside_disc(EYEDIR, LIGHT1_DIRECTION, LIGHT1_SIZE)) {
        COLOR += LIGHT1_COLOR * LIGHT1_ENERGY;
    }
    // Detect spurious enable for a zero-energy or unpopulated slot.
    if (LIGHT2_ENABLED || LIGHT3_ENABLED) {
        COLOR.b = 1.0;
    }
}
