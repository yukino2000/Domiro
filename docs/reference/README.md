# Domiro 公开 API 与文件格式

[开发者文档](../README.md) · [组合示例](../guides/card.md) · [运行原理](../guides/architecture.md)

## Agent 从哪里调用

先选中一次运行，再发现它公开的工具。`arc` 是示例应用定义的名字，不是每个桌宠都具备的内置命令。不要从文件名猜动作，也不要自动选择最近启动的应用。

| 目的 | CLI | 返回值或使用约束 |
| --- | --- | --- |
| 定位实例 | `domiro runs list`、`domiro runs status --run <id>` | `projectId` 标识应用，`runId` 只标识这次启动 |
| 发现动作 | `domiro actions list --run <id>` | 读取 `tools[].name`、`description` 和 `inputSchema` |
| 调用一次 | `domiro actions call <name> --run <id>` | 按需用 `--args` 传 JSON 对象；保留受理结果里的 `executionId` |
| 跟踪或取消 | `domiro actions status --run <id> --execution <executionId>` | 把 `status` 换成 `cancel` 请求取消。再次 `call` 会发起新动作 |
| 接收应用消息 | `domiro events list --run <id>`、`domiro runs connect --run <id>` | 先查公开事件，再按[连接协议](../run-connection.md)订阅；本地控件输入不是公开消息 |
| 接入 MCP 客户端 | `domiro mcp --run <id>` | 启动标准输入输出服务。握手后用 `tools/list` 和 `tools/call`，不需要再启动一个应用 |

CLI 和 MCP 面向同一 Run 的工具。把客户端接到另一个 Run 时，重新发现工具和参数。参见 [Agent 调用指南](../../skills/domiro/SKILL.md) 和[可运行示例](../README.md#示例项目)。

## 应用内接口

| 调用位置 | 接口 | 能力边界 |
| --- | --- | --- |
| JS/TS 行为 | [类型声明](../../packaging/behavior.d.ts) · [行为接口](behavior.md) | 通过 `scene` 访问获准的对象、属性和动作，例如 `scene.callAction('arc', {})` |
| C/C++ 帧模块 | [公开头文件](../../native-behavior/include/domiro_frame_behavior.h) · [帧事件](../events.md#cc-帧模块) | 宿主校验接口请求；原生库本身以当前用户权限运行，不是沙箱 |
| 网页主文档 | [`window.domiro.postMessage`](../events.md#网页表面消息) | 单向发送给获准监听该页面的行为模块；不能直接调用 Agent 工具或读取 `scene` |

以下按读取方查格式。作者填写工程，构建工具生成清单，运行时创建 `runId` 和 `executionId`。不要把运行期 ID 写入工程。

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
