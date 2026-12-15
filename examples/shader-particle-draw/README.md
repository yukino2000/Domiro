# Particle models, images and continuous trails

Two emitters share the same non-flat spear model. The first rotates and scales it through the emitter transform; the tip uses a spatial fragment shader that reads each particle's own `MODEL_MATRIX`. The face texture is sealed in the app. A separate emitter uses the same texture as an RGBA quad. Two particles move along the same parabola, but only the green emitter keeps a continuous ribbon history. See the [particle reference](../../docs/reference/shader-particles.md) for material combinations and limits.

Build `domiro-player` and `domiro-shader-particles-smoke` with testing enabled, then run from the repository root:

```sh
bun scripts/shader-particles-smoke.ts PROBE PLAYER NEW_EVIDENCE_DIR GODOT_TOOL_DIR GLSLANG_TOOL_DIR --draw
```

The smoke packages the authored shaders and assets, then deletes the source copy and temporary author profile. It uses exact one-run manifest digests for offscreen Vulkan rendering. Its pixel checks cover per-instance material inputs, the two texture paths, the moving curved ribbon, the no-trail control, fog, time and ordinary slot reuse. It also compares the first frame with the stock Player and checks abandoned command recording against an uninterrupted simulation.
