# GPU particle attractors

An emitter can declare up to 32 static world-space `attractors`. Each is a `sphere` with a `radius` or a `box` with local `halfExtents`. Like particle colliders, the bounds take optional `position`, `rotation` (a nonzero XYZW quaternion), and positive XYZ `scale`. Sphere radius uses the mean of the three scale axes; box half-extents scale componentwise before applying the orientation. Bounds are fixed for the Run; vector-field textures, negative scale/shear and dynamic fields are not supported.

`strength` defaults to `1` and ranges from `-128` to `128`; negative strength repels. `attenuation` defaults to `1` and ranges from `0` to `8`; the strength multiplier is `(1 − d)^attenuation`, where `d` is normalized radial distance in a sphere or the largest normalized local-axis distance in a box. Points outside (`d > 1`) contribute nothing. An exponent of zero is constant through the surface. `directionality` defaults to `0` and ranges from `0` (radial) to `1` (the attractor's negative local Z axis for positive strength). The host sums the fields in authored order and multiplies each contribution by the current step's particle `MASS`.

The Vulkan host samples fields after `start()` on the birth tick, or after the preceding velocity moves an already-active particle. `process()` reads the sum as `ATTRACTOR_FORCE`; the host never adds it to velocity automatically. For example:

```glsl
void process() {
    VELOCITY += ATTRACTOR_FORCE * DELTA;
}
```

Godot 4.8 RD accepts `render_mode disable_force` and defines `DISABLE_FORCE`, but the RD particle shader does not use it to gate force sampling. Domiro preserves this behavior: the mode does not zero `ATTRACTOR_FORCE` or prevent explicit velocity changes. To ignore forces, do not apply the input in `process()`.

The example distinguishes empty and outside fields, multiplied mass on birth, nonuniformly scaled sphere/box fields, signed cancellation and repulsion. It compares an explicitly integrated trajectory with and without `disable_force`. Re-export existing particle packages with the updated compiler and Player.

Build Release `domiro-player` and `domiro-shader-particles-smoke` with testing enabled, then run the packed source-free fixture on Vulkan hardware:

```sh
bun scripts/shader-particles-smoke.ts PROBE PLAYER NEW_EVIDENCE_DIR GODOT_TOOL_DIR GLSLANG_TOOL_DIR --attractors
```

The smoke checks analytic trajectory samples, stock Player parity, no OpenGL fallback, unauthorized and tampered scenes, malformed field data, and retry after a pre-submit rendering abort. Use `--subemitters` or omit the final flag for the previous particle regressions.
