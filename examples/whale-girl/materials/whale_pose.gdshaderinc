vec3 evening(vec3 base, vec3 n, vec3 eye) {
    return base;
}

// The model, rig and world axes coincide. Rotate about the same pivot as the springs.
global uniform vec3 whale_offset;
global uniform vec4 whale_turn;

void vertex() {
    if (any(notEqual(whale_turn.xyz, vec3(0.0)))) {
        vec4 q = normalize(whale_turn);
        vec3 pivot = vec3(0.0, 2.5, 0.0);
        vec3 p = VERTEX - pivot;
        VERTEX += 2.0 * cross(q.xyz, cross(q.xyz, p) + q.w * p);
        NORMAL += 2.0 * cross(q.xyz, cross(q.xyz, NORMAL) + q.w * NORMAL);
    }
    VERTEX += whale_offset;
}
