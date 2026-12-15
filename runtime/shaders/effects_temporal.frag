#version 450
layout(location=0) out vec4 accumulated;
layout(location=1) out vec2 stateOut;
#ifdef MULTISAMPLE_INPUT
layout(set=0, binding=0) uniform sampler2DMS currentColor;
layout(set=0, binding=1) uniform sampler2DMS currentMotion;
#else
layout(set=0, binding=0) uniform sampler2D currentColor;
layout(set=0, binding=1) uniform sampler2D currentMotion;
#endif
layout(set=0, binding=2) uniform sampler2D previousColor;
layout(set=0, binding=3) uniform sampler2D previousState;
layout(push_constant) uniform TemporalResolve {
    vec4 movingRect, rejectRect;
    vec2 pixelJitter;
    int sampleCount, historyValid;
};
vec4 sample_color(ivec2 p) {
#ifdef MULTISAMPLE_INPUT
    vec4 result = vec4(0.0);
    for (int i = 0; i < sampleCount; ++i) result += texelFetch(currentColor, p, i);
    return result / float(sampleCount);
#else
    return texelFetch(currentColor, p, 0);
#endif
}
vec4 sample_motion(ivec2 p) {
#ifdef MULTISAMPLE_INPUT
    vec4 front = vec4(0.0);
    for (int i = 0; i < sampleCount; ++i) {
        vec4 motion = texelFetch(currentMotion, p, i);
        if (motion.w < 0.0) return motion; // Any translucent sample is ambiguous.
        if (motion.w > front.w) front = motion;
    }
    return front;
#else
    return texelFetch(currentMotion, p, 0);
#endif
}
bool inside_rect(vec2 xy, vec4 rect) {
    return all(greaterThanEqual(xy, rect.xy)) && all(lessThan(xy, rect.zw));
}
void main() {
    vec2 xy = gl_FragCoord.xy;
    ivec2 p = ivec2(xy);
    vec4 current = sample_color(p);
    vec4 motion = sample_motion(p);
    accumulated = current;
    stateOut = vec2(motion.w, 1.0);
    if (historyValid == 0 || inside_rect(xy, rejectRect)) return;
    if (!inside_rect(xy, movingRect)) {
        // Static integration includes fractional silhouettes and blend stacks.
        float age = min(texelFetch(previousState, p, 0).y + 1.0, 8.0);
        accumulated = mix(texelFetch(previousColor, p, 0), current, 1.0 / age);
        stateOut.y = age;
        return;
    }
    // Reconstruct the current grid center before testing motion correspondence.
    if (motion.w < 0.0 || !(dot(motion.xy, motion.xy) < 16.0 * 16.0)) return;
    ivec2 size = textureSize(previousColor, 0);
    vec2 currentAt = vec2(p) + pixelJitter;
    ivec2 c0 = ivec2(floor(currentAt));
    vec2 f = fract(currentAt);
    vec4 shifted = vec4(0.0);
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
        ivec2 at = clamp(c0 + ivec2(x,y), ivec2(0), size - 1);
        float weight = (x == 0 ? 1.0 - f.x : f.x) * (y == 0 ? 1.0 - f.y : f.y);
        shifted += sample_color(at) * weight;
    }
    current = accumulated = shifted;
    // Disocclusions and translucent motion have no unique correspondence.
    if (motion.w <= 0.0 || !(motion.z >= 0.0 && motion.z <= 1.0)) return;
    vec2 location = vec2(p) + motion.xy;
    ivec2 base = ivec2(floor(location));
    vec2 frac = fract(location);
    vec4 history = vec4(0.0);
    float age = 0.0, matched = 0.0;
    vec4 emptyHistory = vec4(0.0);
    float emptyWeight = 0.0;
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
        ivec2 at = base + ivec2(x, y);
        if (any(lessThan(at, ivec2(0))) || any(greaterThanEqual(at, size))) continue;
        float weight = (x == 0 ? 1.0 - frac.x : frac.x) * (y == 0 ? 1.0 - frac.y : frac.y);
        vec2 old = texelFetch(previousState, at, 0).rg;
        if (old.x >= 1.0 && abs(old.x - 1.0 - motion.z) < 0.00015) {
            history += texelFetch(previousColor, at, 0) * weight;
            age += old.y * weight;
            matched += weight;
        } else if (old.x == 0.0) {
            emptyHistory += texelFetch(previousColor, at, 0) * weight;
            emptyWeight += weight;
        }
    }
    if (matched < 0.25) return;
    // Only a matched foreground may recover fractional coverage from empty taps.
    history = (history + emptyHistory) / (matched + emptyWeight);
    vec4 lo = current, hi = current;
    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
        vec4 neighbor = sample_color(clamp(p + ivec2(x,y), ivec2(0), size - 1));
        lo = min(lo, neighbor);
        hi = max(hi, neighbor);
    }
    age = min(age / matched + 1.0, 4.0);
    accumulated = mix(clamp(history, lo, hi), current, 1.0 / age);
    stateOut.y = age;
}
