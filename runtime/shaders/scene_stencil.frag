// SPDX-License-Identifier: MIT
#version 450
// Stamp geometric coverage through fixed-function depth/stencil without
// evaluating ALPHA or emitting a color/owner value.
layout(early_fragment_tests) in;
void main() {}
