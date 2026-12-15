# 绑定移动关节的粒子发射口

`mouth.scene.json` 特意使用同一个活动下颌关节供三个发射器采样。发射器的 `position` 写关节局部偏移；着色器在 `start()` 把 `EMISSION_TRANSFORM` 写入新粒子的 `TRANSFORM`，并分别写入 0、半速和全速的 `EMITTER_VELOCITY`。速度来自已提交的世界发射点，不来自相机或粒子。粒子一旦出生，就不随下颌拖动。另一个实例的下颌保持静止，不受第一个实例影响。

构建启用了测试的 Player 和 `domiro-shader-particles-smoke`，然后在仓库根运行：

```sh
bun scripts/shader-particles-smoke.ts PROBE PLAYER NEW_EVIDENCE_DIR GODOT_TOOL_DIR GLSLANG_TOOL_DIR --moving-source
```

探针通过原生 `PlaybackScene` 播放已封装的 `travel` 片段：下颌外移、暂停、反向。脚本删除临时作者文件，用单次 manifest 摘要在硬件 Vulkan 上检查实际蒙皮下颌、0/.5/1 倍出生速度、停住／反向时旧粒子的独立轨迹，以及同一帧重画、提交前中止和重试。静态 stock Player 导出与初始帧一致。详见[发射口规则](../../docs/reference/shader-particles.md#绑定移动发射口)。
