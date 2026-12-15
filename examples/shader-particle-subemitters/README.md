# GPU particle subemitters

Set `subEmitter` to an emitter ID in `scene.particles` to route Godot's `emit_subparticle(transform, velocity, color, custom, flags)` from `start()` or `process()`. A producer has at most one target; multiple producers may share a target. A target must declare `emitting: false`. Chains are allowed, missing targets and cycles are rejected, and links are sealed by the same scene digest as the shader programs. Re-export old particle packages with the updated shader compiler and Player.

Each tick the Vulkan host dispatches all producers before their target. The GPU queue holds at most the target's `amount` records for that tick. `emit_subparticle()` returns `false` without a link or on queue overflow. `true` means the record was queued, not that the child has an inactive slot: live particles are not replaced, and unconsumed records are discarded at the next tick. Do not rely on the order of submissions racing within one GPU dispatch.

| Producer flag | Retained value in the child | Child `start()` flag (true when omitted) |
| --- | --- | --- |
| `FLAG_EMIT_POSITION` | World position (fourth transform column) | `RESTART_POSITION` |
| `FLAG_EMIT_ROT_SCALE` | First three transform columns | `RESTART_ROT_SCALE` |
| `FLAG_EMIT_VELOCITY` | Velocity | `RESTART_VELOCITY` |
| `FLAG_EMIT_COLOR` | Color | `RESTART_COLOR` |
| `FLAG_EMIT_CUSTOM` | Custom data | `RESTART_CUSTOM` |

Omitted fields start at origin, identity basis, zero velocity, white color, or zero custom data respectively. The child can initialize these in `start()`, for example copying `EMISSION_TRANSFORM[3]` when `RESTART_POSITION` is true. Inherited velocity first moves the child on the following tick. Queues and live particles are scoped to the render session and are never shared across Runs.

This example emits from the parent's `start()` and again when its `process()` detects contact. Magenta and cyan children distinguish the two sets of restart flags; the cyan child emits a green grandchild on the same tick. A second submission on the contact tick overflows the one-record queue, while a submission on the next tick is accepted but cannot replace the still-live child. An unlinked copy of the parent checks the false result without spawning anything.

A separate one-shot producer emits on its last active tick. The child stays visible after the producer expires and then expires on its own schedule; the scene clock does not stop at the producer's lifetime boundary.

To verify the packed, source-free example on Vulkan hardware, build Release `domiro-player` and `domiro-shader-particles-smoke` with testing enabled and run:

```sh
bun scripts/shader-particles-smoke.ts PROBE PLAYER NEW_EVIDENCE_DIR GODOT_TOOL_DIR GLSLANG_TOOL_DIR --subemitters
```

The test also checks stock Player parity, graph validation, digest tampering, no-link controls, and that a pre-submit rendering abort replays the same queue work. Omit `--subemitters` and use a separate evidence directory to run the existing [collision regression](../shader-particles/).
