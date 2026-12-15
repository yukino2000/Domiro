# API 与文件格式

[开发者文档](../README.md) · [组合示例](../guides/card.md) · [运行原理](../guides/architecture.md)

参考页按**谁读这份数据**组织。工程字段由作者填写，构建出的清单由运行时读取，运行 ID 则由一次启动产生。例如，`application.id` 标识同一个应用，`runId` 只指向这次启动，`executionId` 只标识某次动作。不要把后两者写进工程。

## 作者输入

| 入口 | 对象与查询 |
| --- | --- |
| [工程、相机、窗口](project.md) | `domiro.project.json`、相机纹理、显示表面、环境、画质、配置查询 |
| [场景和资产](assets.md) | GLB、模型与网格、材质、骨架、动力学、反射探针、烘焙间接光 |
| [面板](panel.md) · [JSON Schema](../../ui-panel/panel.schema.json) | 控件、布局、样式、输入与命中、CanvasItem |
| [动作、呈现与轨道](actions.md) | `actions.sources`、`mcp.tools`、计划节点、标记绑定、属性片段与参数约束 |
| [行为与权限](behavior.md) | JS/TS 工厂、C/C++ 帧接口、可见对象、读写范围与授权 |

## 运行与集成

| 接口 | 何时使用 |
| --- | --- |
| [CLI 和交付](cli.md) | 静态检查、预览、构建、直接运行、完整性校验、登录启动、查询 Run、等待或取消动作 |
| [事件目录](../events.md) | 选择本地控件、框架事件或公开业务事件，声明消息和载荷 |
| [Run 连接](../run-connection.md) | 订阅、只读票据、双向消息、断线恢复 |
| [属性操作](../script-properties.md) | 用脚本读写已有对象，处理动画占用和权限冲突 |

## 渲染与着色器

`.gdshader` 和 `.shader` 使用同一语言子集。先确认 `shader_type`，再查该宿主的阶段、输入来源、后端与不兼容组合。具体绑定见[着色器实战](../guides/shaders.md)。

| 着色器或能力 | 典型任务 |
| --- | --- |
| [spatial](shader-spatial.md) | 模型顶点、光照、透明、遮罩、深度、材质和镜头输入 |
| [canvas_item](shader-canvas.md) | 二维画布、贴图、灯光与轮廓遮挡 |
| [sky](shader-sky.md) | 天空背景、辐射采样、不同分辨率的绘制阶段 |
| [fog](shader-fog.md) · [雾体用法](../fog.md) | 在空间内定义密度、颜色和发光 |
| [particles](shader-particles.md) | 发射、碰撞、生命周期、实例外形与拖尾 |
| [texture_blit](shader-blit.md) | 在声明的纹理之间取样、混合和写出 |
| [语言函数](shader-intrinsics.md) · [上游名称索引](shader-registry.md) | 阶段与 GLSL 版本限制；区分 Godot 原有名称和 Domiro 能实际提供的数据 |

## 快速定位配置

在工程的上层目录运行：

```powershell
domiro config schema application.id
domiro config list --project ./my-desk
domiro config effective --project ./my-desk
domiro config describe application.entryScene --project ./my-desk
```

`schema` 不读项目，适合查字段和选择器。`list` 查看项目声明，`effective` 查看合并结果，`describe` 查看某个字段。上述命令不能证明显卡或桌面后端可执行该组合；还需要实际构建和运行。
