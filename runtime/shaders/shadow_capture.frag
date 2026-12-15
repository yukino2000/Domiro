#version 450
// SPDX-License-Identifier: MIT
layout(location=0) flat in vec3 worldPosition;
layout(location=0) out vec4 captured;
void main() {
    captured=any(isnan(worldPosition)) || any(isinf(worldPosition)) ?
        vec4(0.0,0.0,0.0,-1.0) : vec4(worldPosition,1.0);
}
