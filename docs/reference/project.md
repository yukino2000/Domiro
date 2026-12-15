# 工程、相机和显示

创建 `domiro.project.json`，必填 `format:"domiro.project/1"` 和 `application:{id,entryScene}`。`id` 非空白，打包时最多 256 UTF-8 字节；`entryScene` 指向本工程的 `domiro.scene/1`。路径相对**工程根**，不是引用者所在目录；不得使用绝对路径、冒号、NUL 或独立 `..` 段，解析链接后仍须留在根内。原生代码源文件另用更严格规则。视觉 ID（如表面、相机、面板、属性片段 ID）为 1–96 个 ASCII `[A-Za-z0-9._:-]`，不要将此规则套到所有应用名称或节点 ID。

从外部模型开始时，先跟[资产指南](../guides/assets.md)导入一份可编辑工程。用本页核对镜头、视口、窗口和渲染选项，不在场景文件里复制项目根配置。

| 可选根组 | 写在哪里 |
|---|---|
| `camera`、`cameras`、`cameraTextures`、`viewports`、`display`、`rendering`、`environment`、`profiles` | 本页；项目环境和相机覆写不是场景资源中的天空、反射探针或烘焙光照声明。 |
| `actions`、`mcp`、`presentation`、`propertyClips` | [动作和属性](actions.md) |
| `events`、`messages` | [公开业务事件与本地事件](../events.md)、本页的[外部消息声明](#声明接收外部消息) |
| `ui`、`canvasItems`、`canvasLights`、`canvasOccluders`、`canvasProjection` | [面板和四边形](panel.md#用-canvasitem-着色)、[2D 灯光、遮挡与投影](shader-canvas.md) |
| `deformation`、`attachments`、`jointChains`、`interaction` | [模型、骨骼与动力学](assets.md) |
| `materialUniformOverrides`、`shaderGlobals`、`textureBlits`、`textureBlitFormats` | [材质和着色器宿主](assets.md)、[可绘制纹理的格式与取样](shader-blit.md) |
| `behaviors`、`nativeFrame` | [行为与原生 SDK](behavior.md) |

## 查可写项与生效值

```powershell
domiro config schema 'camera.orthoHeight'
domiro config schema 'ui.panels[].transform.position'
domiro config describe rendering.msaa --project .\examples\ribbon-chain
```

以上是 **PowerShell 查询示例**；最后一条从仓库根运行，也可以把路径换成自己的工程。`schema` 不读工程，根清单与打包器共用；可查已登记的工程字段及公开资源语法（如 `panel`、`mesh`、`material`、`action`）。目录项用 `[]` 表示数组元素、`*` 表示作者命名的键。它不探测设备或解析实际资源。若在 Windows PowerShell 5.1 中把中文 JSON 通过管道送给 `ConvertFrom-Json`，可先在当前会话执行 `[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)`，不必修改配置文件。更多查询见[作者文件速查](../project.md#配置发现先看允许项再看工程值)。

`list [--project <root>]` 返回显式组；`effective [--project <root>] [--profile <name>]` 展示合并后的值；`describe <key>` 另给 `state`、`source`、`access`、`availability`、约束和平台等已有元数据。实际数组元素用 `[0]`。`authored`/`default`/`unset`/`generated` 分别表示显式值、登记默认、未设和生成字段说明。`manifest.*` 不读取成品、也不计算生成值；`conditional` 或 `unregistered` 不证明可构建。以上不读入口场景，也不加载脚本。

构建只为显式 `--profile <name>` 应用 `profiles.<name>`。该项只允许 `rendering`；有效顺序是登记默认 → 工程 → profile。覆写项省略 `rendering` 表示不覆写；显式 `rendering:{}` 则替换整组。配置查询能展示某些通用对象的覆写结果，但不放宽构建支持的字段。

## 声明接收外部消息

选写 `messages:{inbound:[{type,payloadSchema,description?},…]}`，须 1–64 项。`type` 唯一，为 1–120 个 ASCII `[A-Za-z0-9._-]`；描述省略为 `""`、最多 4096 UTF-8 字节。`payloadSchema` 是根为 `type:"object"` 且 `additionalProperties:false` 的[受限 schema](actions.md#输入与公开事件-schema-方言)。这是接收白名单，不是 `events.public` 发布者；程序还须声明对 `message.<type>` 的精确监听。连接和应答见 [Run 连接](../run-connection.md)，应用内分发见[事件目录](../events.md)。

## 窗口与视口

`display:{surfaces:[...]}` 为 1–16 项，第一项为主表面，`id`、`viewport` 各自在本命名空间唯一。省略 `display` 时，绑定使用默认表面 `main`、视口 `desktop`。

| `surfaces[]` 字段 | 约束及默认 |
|---|---|
| `id,viewport,layer,extent` | 必填；`layer`: `regular`、`overlay`、`wallpaper`。 |
| `extent` | `{mode:"fixed",width,height,unit:"dip"}`，宽高整数 16–2048 DIP；或 `{mode:"monitor"}`，不带尺寸和单位。`wallpaper` 只用 `monitor`。 |
| `transparent?` | 布尔；默认 `layer != "regular"`。 |
| `borderless?` | 布尔；默认非 `regular` 或 `monitor`。`monitor` 必须无边框。 |
| `windowMovable?`、`resizable?` | 布尔；前者默认非 `monitor`，后者默认 `regular` 且非 `monitor`。`monitor` 两者均不可启用。 |

Player 还校验旗标组合（不透明普通窗口，或透明、无边框、不缩放的表面）；平台/桌面环境可能进一步拒绝。`wallpaper` 主表面不可承载抓握输入。面板窗口装饰不继承表面值；见[面板放置](panel.md)。

在 Windows 上，`wallpaper` 在桌面图标下显示。若图标和壁纸容器是 `Progman` 的同级子窗口，Player 将壁纸放在 `SHELLDLL_DefView` 之后、`WorkerW` 之前，并在桌面父窗口使用 `WS_EX_NOREDIRECTIONBITMAP` 时对壁纸采用相同标志。经典桌面仍使用图标宿主后方的 `WorkerW`。窗口始终提交由 Domiro 合成的单张带透明度图像，不把窗口置顶到图标或应用前面。Explorer 恢复时会重新检查挂载和层级。

### 相机

- **命名式** `cameras` 1–64 项，每项 `{id,projection,eye,target,up,orthoHeight?,fovYDegrees?,near?,far?}`。`projection` 为 `orthographic` 或 `perspective`，三个向量为有限、可用 binary32 表示的 XYZ；视向不得为零或与 up 平行。同 `viewports:[{id,camera}]` 使用：每个表面视口恰一条，`camera` 引用已声明 ID。多个视口可选同一相机。
- **单镜头** `camera:{projection?,eye?,target?,up?,orthoHeight?,verticalSize?,fovYDegrees?,near?,far?}`，与命名式互斥。投影默认正交，向量默认 `[0,0,5]`、`[0,0,0]`、`[0,1,0]`；`verticalSize` 是正交高度别名，不可与 `orthoHeight` 同写。需要输出该镜头时使用单视口；省略或只写默认投影可以不生成相机表，实际渲染也可能自动取景。
- **共同约束**：正交高度默认 2 世界单位、严格正，只用于正交；透视垂直 FOV 默认 60°、范围 `(0,180)`，只用于透视。裁剪距离为正，`near < far`，默认 `0.1`、`1000` 世界单位。运行中选择已声明相机用 `camera.activate` 绑定。
- **3D 层掩码**：相机声明 `cullMask`（默认 `4294967295`），场景 `instances[]` 声明 `renderLayers`（默认 `1`）。两者都是 0–4294967295 的整数；只有按位与非零的实例在该相机可见、可拾取。一个实例可同时属于多个层，`renderLayers:0` 不在任一相机的颜色或拾取中出现。镜头切换只替换该视图的选择。方向阴影的投射策略与相机层独立。这不是 `display.surfaces[].layer`，不改变桌面窗口、UI 或物理层。

选择关系是 `display.surfaces[].viewport` → `viewports[].id` → `viewports[].camera` → `cameras[].id`。只想先看到模型时，使用[资产指南的单镜头完整工程](../guides/assets.md#3-更换材质灯和镜头)，不用为一台相机另设窗口。给材质用的[相机纹理](../project.md#在材质中读取命名相机)可引用没有绑定任何呈现表面的相机。

相机也可声明 `environment` 和 `exposure`。`exposure` 是独立的手动线性 HDR 倍率，`(0,65504]`，默认 1；每个镜头在显示色调映射前应用一次，不改变 Alpha、光能量或环境采样，也不测量图像亮度。该规则同样适用于渲染为纹理的相机画面。环境光和手动曝光目前需要 Vulkan。

## 环境光

同一套 `environment.ambient` 配置可写在用户 `~/.domiro/config.json`（根 `{"format":"domiro.config/1","environment":{…}}`）、`domiro.project.json` 根或相机条目内。构建时按**内置 → 用户 → 工程 → 当前镜头**逐字段覆盖；缺失才继承，`false` 和 `0` 不继承。成品内封存解析结果，Player 不读取用户的构建配置；镜头切换只改变该视图，另一个视图仍使用它自己的镜头和环境值。

| `ambient` 字段 | 含义与内置默认 |
|---|---|
| `enabled` | 是否启用环境光，默认 `true`。 |
| `source` | `color` 或 `sky`；场景拥有天空时默认 `sky`，否则 `color`。显式 `sky` 需要入口场景声明 `environment.sky`。 |
| `color` | 线性 RGB，每分量 `[0,1]`；默认 `[0,0,0]`。只用于 `color` 来源。 |
| `intensity` | 非负、有限的 binary32 倍率；默认 `1`。 |

天空资源只在**场景**的 `environment.sky` 声明；上述 `source` 只选择环境光来源，不会替换或关掉可见天空。环境光响应由材质自身负责：普通受光材质获得环境漫射；受支持的 `spatial` 材质还可使用预过滤天空镜面反射。不为材质另配环境颜色，无光照或自定义直接片元输出不受影响。旧包保留历史光照。

[离屏硬件烟测](../../scripts/environment-precedence-smoke.ts)用临时用户配置构建正式应用包，删除作者源码后验证跨视图继承、独立背景和色调映射前的曝光。

## 渲染配置

| `rendering` 字段 | 允许值；默认 |
|---|---|
| `style` | 仅 `toon`；`toon` |
| `msaa` | `1`、`2`、`4`、`8` 每像素样本；`1`（不启用） |
| `textureFilter` | `nearest`、`linear`、`linear-mipmap`；`nearest` |
| `targetFps` | `30`、`60`、`120` 帧/秒；`60`，桌面目标不是实测吞吐 |
| `temporalAA`、`directionalShadows` | 布尔；均 `false` |
| `viewTransform` | `standard`、`agx`；`standard` |

有效配置可能生成 `renderQuality`，不是作者字段；显式设置某些能力项，即使等于默认值，也要求配套 Player。先用 `config describe rendering.msaa --project <root> --profile <name>` 核对配置来源，再用显式后端导出对照帧。支持取决于设备和效果组合；参见 [CLI 与交付](cli.md)及[渲染与画质复验](../maintainers/testing.md#渲染与画质)。

120 FPS 对应约 8.33 ms 的帧间隔。Windows 下用 `domiro run <成品目录> --desktop --profile-frames <新文件>` 在动作期间采样，停止后用 `domiro profile frames <文件>` 比较相邻呈现的间隔、渲染线程和场景更新时间。不要用请求的刷新率或 GPU 利用率代替实测帧率。

单表面的蒙皮动画可以复用不可变拓扑和 UV。Windows Vulkan 在纯顶点程序、无世界空间依赖的场景里按索引传递局部姿态，逐个索引顶点归一化，有接缝或缺失法线的面仍按原始拓扑处理。阴影、时域抗锯齿、其他几何写入者等情况会保留相应的完整数据路径。此优化不降低分辨率或采样数，也不是 GPU 蒙皮。

Windows 单表面在合成器交回可用的呈现目标后，可以直接向渲染线程提交下一帧，不用再排到下一次动画更新之后。多表面仍合并请求。Vulkan 为透明排序或阴影读取顶点程序结果时，只传输覆盖所需顶点的连续行，保持原始顶点地址。动画、发束模拟和相机运动改变画面时仍然需要 GPU 逐帧绘制。

**实现入口**：[配置目录](../../cli/config-metadata.ts)、[查值与合并](../../cli/settings.ts)、[打包校验](../../cli/app-pack.ts)、[Player 呈现解析](../../player/presentation.hpp)。
