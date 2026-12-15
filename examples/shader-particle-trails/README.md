# 作者空间着色器塑造粒子拖尾

本例把两份 `spatial` 材质（`.gdshader` 和 `.shader`）分别绑定到 `trail.material`。`vertex()` 读取 `UV.y` 作为样本年龄，收窄截面并旋转局部 `VERTEX.xz`；`fragment()` 读取同一 varying。两个正交视角观察同一世界带面，反面视角验证单面剔除。另有默认拖尾和无拖尾的对照。完整输入规则见[粒子参考](../../docs/reference/shader-particles.md#实例绘制和连贯拖尾)。

使用已授权的专用作者目录及只读作者配置运行：

```sh
bun scripts/shader-particle-trail-smoke.ts PLAYER NEW_EVIDENCE GODOT_DIR GLSLANG_DIR RESERVED_SOURCE READONLY_PROFILE
```

程序不写入信任，临时作者文件移除后，从独立的封装目录运行 stock Player，以一次性 manifest 摘要授权 `--render-manifest --sample-time 0.5`。验证不同角度的拖尾宽度与单面可见性、默认和无拖尾对照、时间采样、拒绝未授权和篡改包。不启动桌面窗口或动作。
