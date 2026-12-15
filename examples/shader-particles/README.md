# Authored particle emitters

This scene executes Godot 4.8 `shader_type particles` programs in Vulkan compute, with one independent persistent pool per emitter. The lower two emitters use `rising.gdshader` and `rising.shader`; an opaque mesh occludes the blue emitter. Call `change` on the Run to animate the left emitter's `tint` through a typed property clip. The upper emitters use `contact.gdshader` to show verified contact in green, a clear miss in blue, or unexpected inputs in red.

## Authoring and execution

Add `particles` to a `domiro.scene/1` scene. An emitter requires a unique `id`, a project-relative `shader` path, `amount` (1–512), and `lifetime` (seconds, 1/60–60, rounded to the nearest simulation tick). Optional fields are `position` (world-space emitter translation), `size` (world units for the quad), `seed` (unsigned 32-bit), `emitting` (default true), `oneShot` (default false), and reflected numeric `uniforms`. A scene may contain up to eight emitters. Bind a property track with `{ "particleEmitter": "left", "property": "uniforms.tint" }`.

The emitter starts at scene tick zero. Slots are born in index order across each lifetime. After a slot starts, `process()` runs on each active tick, including the birth tick with `RESTART` set. `start()` initializes the slot; without `disable_velocity`, the last tick's velocity moves existing particles before `process()`. Initialize `TRANSFORM = EMISSION_TRANSFORM` in `start()` to use the emitter's authored position. `COLOR`, `CUSTOM`, `TRANSFORM`, `VELOCITY`, and `USERDATA1` through `USERDATA6` persist between ticks of a slot. `ACTIVE = false` kills the slot until its next scheduled birth. One-shot emitters do not repeat; their live particles finish their own lifetimes. Unchanged-time redraws do not advance state. There is no public particle pause, seek, or restart command.

Production Player samples the steady scene clock at 60 simulation steps per second regardless of display cadence. A fresh render session starts a new pool. Absent intermediate renderer snapshots, catch-up ticks use the newest observed uniform values. Particles draw as unlit transform-oriented quads with premultiplied alpha. They depth-test against opaque geometry, do not write depth, and are not pickable. Without translucent mesh geometry they blend in stable emitter/slot order; with translucent meshes the renderer interleaves active particle centers and triangle centers back to front. Volumetric fog attenuates each particle fragment at its actual depth. Intersecting translucent surfaces are not order-independent.

Build with the local pinned Godot compiler and glslang; Player loads only the digest-bound scene and shader artifacts. Use the normal shader release consent or a one-run exact manifest digest. Player does not need the Godot editor or source files. This compute/instance host requires Vulkan; OpenGL does not silently skip emitters. Particle compute shaders do not support texture uniforms, and particle emitters do not participate in directional shadow casting or temporal AA. See the [attractor example](../shader-particle-attractors/) for force inputs, the [subemitter example](../shader-particle-subemitters/) for linked emissions, and [models, images and trails](../shader-particle-draw/) for alternate drawings.

## Collision inputs

An emitter's optional `colliders` array declares up to 32 entries, tested only by that emitter. Static primitives take `shape: "sphere"` with `radius`, or `shape: "box"` with local `halfExtents: [x,y,z]`. Optional `position` defaults to `[0,0,0]`, `rotation` is a nonzero XYZW quaternion normalized during packing (default `[0,0,0,1]`), and `scale` defaults to `[1,1,1]`. Positions are bounded to ±65536 world units; each scale, sphere radius, and box half-extent is in `[0.001,100]`. Spheres use mean scale; boxes scale their half-extents componentwise before rotation.

Select `{"shape":"model","instance":"umbrella"}` for actual scene-surface contact. This follows the instance's committed rigid motion without rebuilding its local mesh BVH. Add `"deformed":true` to follow committed CPU-posed triangles, e.g. a folding skinned canopy; no other model becomes a collider. This must agree across emitters selecting the same instance. GPU vertex-deformed meshes, collision layers, SDF, height fields, and alpha/raster coverage as physical shape are not supported. See the [particle reference](../../docs/reference/shader-particles.md#出生选择碰撞与吸引力) for bounds.

The emitter's `collisionRadius` is a separate base particle radius in `[0,128]` world units (default `0.01`); it does not use the draw `size`. `render_mode collision_use_scale` multiplies it by the mean length of the current `TRANSFORM` basis columns. The host tests overlap after `start()` on birth or after velocity integration, then supplies read-only `COLLIDED`, `COLLISION_NORMAL` (world space), and `COLLISION_DEPTH` to `process()`. Misses clear both numeric inputs. A single grazing contact within `0.001` units can report a negative depth. Primitive hits combine in authored order, followed by the deepest contact per selected mesh in scene order. This is discrete detection, not swept intersection. Author bounce, push-out, and velocity response in `process()`.

## Reproduce the offscreen hardware check

Build the Player and `domiro-shader-particles-smoke` targets with testing enabled. Then run:

```sh
bun scripts/shader-particles-smoke.ts PROBE PLAYER NEW_EVIDENCE_DIR GODOT_TOOL_DIR GLSLANG_TOOL_DIR
```

The script compiles the authored project in a disposable author profile, deletes the author sources, and checks rendered pixels at fixed time samples on Vulkan hardware. The contact shader verifies world normals and depths for scaled spheres, rotated nonuniform boxes, ordered overlaps, and a negative grazing depth. Three consecutive frames show a clear miss, collision after integration, and the result of authored velocity response. The script also checks stock Player parity, scene digest tampering, malformed collision record rejection, OpenGL rejection, and retry after an unsubmitted GPU command. No user desktop, input, or persistent trust is changed.

For selected-model motion and skinning, the offscreen Vulkan witness uses an existing read-only test grant for an exclusively reserved root:

```sh
bun scripts/particle-model-collision-smoke.ts PROBE RESERVED_SOURCE READONLY_PROFILE GODOT_TOOL_DIR GLSLANG_TOOL_DIR NEW_EVIDENCE_DIR
```

It checks rain before and after a collider moves and rotates and a skinned surface folds, plus an unselected roof, the vacated area, default bind-pose behavior and the shader's observed upward normal and positive penetration.
