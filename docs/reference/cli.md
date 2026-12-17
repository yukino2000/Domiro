# CLI、产物与交付

以下使用发行包的 `domiro`。CLI 由用户已安装的 Node.js 22.16+ 或 Bun 运行；平台包不内置运行时。可直接用 `node <平台包>/bin/domiro_cli.mjs` 或 `bun --no-env-file <平台包>/bin/domiro_cli.mjs`；Windows 的 `bin/domiro.exe` 是启动器，涉及授权的命令应使用发行入口。源码仓库的纯配置命令可用 `bun cli/domiro.ts`。构建、离线渲染和 Run 需要配套原生工具，发行 CLI 在自己的 `bin` 目录定位它们；不要混用旧 Player。扩展和平台范围见[安装与构建](../guides/build.md#按功能准备其余组件)。`--project` 默认为当前目录；`--profile <name>` 选择工程配置，不选择 GPU 后端。

Windows PowerShell 中先确认拿到预期发行包：`(Get-Command domiro).Source`、`domiro --help`。普通工程命令与 Run 控制是两类入口：前者读 `--project`，后者按 `--run` 精确寻址；安装在同一目录不是同一个 Run。本页的运行示例以 Windows 为准，Linux 桌面差异不在此流程中验收。

## 检查、输出、构建

### 不开窗口，先生成并核对成品

从仓库根目录运行以下**完整构建示例**。这份工程只有场景与数据动作。输出目录必须尚不存在；路径加引号可含空格：

```powershell
$project = (Resolve-Path .\examples\desk).Path
$app = Join-Path $env:TEMP ('domiro-desk-' + [guid]::NewGuid().ToString('N'))
domiro scene inspect --project $project
if ($LASTEXITCODE -ne 0) { throw '场景检查失败' }
domiro build --project $project --output $app
if ($LASTEXITCODE -ne 0) { throw '构建失败；不要用旧成品继续' }
& (Join-Path $app 'domiro-player.exe') --check-manifest (Join-Path $app 'app.manifest.json') | Out-Host
if ($LASTEXITCODE -ne 0) { throw '成品校验失败' }
```

预期场景报告含 12 个三角形、成品清单的项目 ID 是 `example.desk`、工具表有 `pause`，原生检查返回 `domiro.player-check/1`。这里没有 Run，也没有登录启动项。要实际执行工具，继续[下方的无头示例](#使用一个指定-run)；如果只做检查，确认 `$app` 是本例新建目录后可直接删掉它。

| 目标 | 命令与结果 |
|---|---|
| 新建项目 | `domiro init <new-directory>`；产生入口场景与作者文件。 |
| 不加载程序地查配置 | `domiro config schema [<key>]`；`config list [--project <root>]`；`config effective [--project <root>] [--profile <name>]`；`config describe <key>` 可用同样两个选项。见[配置查询](project.md)。 |
| 查初始几何与材质 | `domiro scene inspect [--project <root>]`；JSON，读工程与依赖，取 rest；有 shader 可用随包私有编译器做反射，但不执行着色阶段或应用脚本。无 `--profile`。 |
| 导入或检查源网格 | `domiro import gltf <input.glb\|input.gltf> <new-root>`；`domiro mesh inspect <file.mesh>` 展开二进制网格供检查。只支持 `.mesh`；旧工程见[一次性迁移](assets.md#从场景引用可编辑网格)。 |
| 编辑源网格 | `domiro mesh edit <file.mesh> --op <operation-json> [--output <new.mesh>]`；`domiro mesh split-edge <file.mesh> <vertex-a> <vertex-b> <t> <new-id> [--output <new.mesh>]`。省略输出路径时打印检查对象，指定后新建二进制文件。见[资产编辑](assets.md)。 |
| 生成预览缓存（不上桌面） | `domiro scene cache --output <cache-directory> [--project <root>] [--profile <name>] [--watch]`。 |
| 启动源工程预览 | `domiro scene preview [--project <root>] [--profile <name>] [--cache <directory>] [--watch]`；构建并启动桌面 Run，会执行声明的行为和着色器，不是静态检查。 |
| 导出单帧 | `domiro scene render --output <new.tga> [--project <root>] [--profile <name>] [--backend cpu\|gpu] [--gpu-backend auto\|vulkan\|opengl]`；默认 GPU/auto。作者 shader 需要 GPU；CPU 不接受 `--gpu-backend`，也不能替代材质场景。返回 `native-cpu` 或 `native-gpu`，GPU 另报告 `renderer`。不播放行为脚本，不捕捉系统窗口或原生控件。 |
| 探测设备 | `domiro gpu info [--gpu-backend auto\|vulkan\|opengl]`；设备探测不是帧的实测后端证据，帧导出的 `renderer` 才是实际写帧的报告。 |
| 交付独立应用 | `domiro build --project <root> --output <new-app-directory> [--profile <name>]`；静态检查并安全发布到新目录，不启动应用、不覆盖现有目标。入口场景声明 [`bakedGI`](assets.md#烘焙漫反射-gi) 时，也在此步计算并封存漫反射光照。 |
| 保存一个房间的反射环境 | `domiro bake reflection --app <app.manifest.json> --origin <x,y,z> --output <new.tga>`。从指定世界位置（如 `--origin 0,1.5,-2`）用配套 Vulkan Player 离屏采集六个方向，执行场景的着色器。输入须是带 `renderScene` 的静态成品，不启动桌面 Run，不捕捉桌面。输出为按粗糙度预过滤的线性 RGBE 数据，不是普通截图或漫反射光照贴图；不会覆盖文件。 |

## 核对成品再运行

`app.manifest.json` (`domiro.app/1`) 是构建产物。`tools`、`renderQuality`、`shaderPrograms`、`revision` 和生成的槽、范围都不是作者字段。发布时请复制整个输出目录，不要把 `scene.tri` 当作可单独编辑或分发的场景。

`domiro build` 和桌面源码预览 `domiro scene preview`（含 `--watch`）在展开后达到 64 行绘制数据时改用索引几何。`scene.tri` 的 `DOMIRO_TRIANGLES 2` 头后是二进制数据：模型局部顶点、索引和按顺序引用网格的实例变换。UV 接缝与法线硬边仍有独立的顶点；骨骼着色器使用不同绑定表时可分开存储。每个网格至多 65,536 个顶点时用 16 位索引，否则用 32 位。位置、法线、第一套 UV 不能无损表示为单精度时保留双精度。`scene.render` 按材质范围引用同一份几何；`domiro.pose/3` 只补充变形所需的信息，二者都校验几何摘要。检查这类姿态时用 `domiro-pose --asset <pose-文件> --geometry <同一目录的scene.tri>`。不能混搭两个包的资源。

小场景仍可使用文本 `DOMIRO_TRIANGLES 1`；数据缓存命令 `scene cache` 和原始场景渲染 `scene render` 保留文本消费者路径。新版 Player 也能读取旧成品。预览和发布的修订号可能不同。文件共享减少磁盘占用与解析成本，不是 GPU 实例化：运行时仍按实例生成动态绘制和拾取数据，纹理分辨率与显存预算不变。

预览监视在原有预算内按遍历顺序保留能容纳的网格，复用冻结的顶点和索引，每次重新验证材质与纹理依赖。文件按块校验摘要，启动新 Player 前释放待发布的缓冲区。输出的 `reusedMeshes` 和 `tessellatedMeshes` 是网格复用和重建计数，不是整包命中率。重载时旧窗口会持续到新窗口可用，测峰值应同时计入编译器和两代 Player，不能只看单进程静置值。

成品内的 Player 负责独立启动、启动设置和单帧导出；Host 供无窗口运行。`domiro gpu info` 和 `domiro scene render` 分别调用随 CLI 安装的 Player 的 `--gpu-info` 和 `--render-manifest`，简单三角形与完整场景共用渲染后端。平台包和成品都不需要单独的 `domiro-render`；旧成品无需修改。

用与成品配套的 Player 只读检查，例如在 Windows：

```powershell
.\app\domiro-player.exe --check-manifest .\app\app.manifest.json | Out-Host
```

这里验证清单和资源并返回能力报告（`domiro.player-check/1`），不挂载行为、不执行 shader、不启动桌面，也不验证实际 GPU 是否可用。成品单帧可直接用 `domiro-player --render-manifest <app.manifest.json> --output <file.tga> --backend cpu|gpu`；GPU 可选 `--gpu-backend`，显式选择不回退。`auto` 只在设备准入条件下回退 OpenGL；仅 Vulkan 的宿主不降级。

对带固定尺寸副表面的 GPU 成品，`--surface <id>` 可选该表面的初始镜头和输出尺寸；省略则渲染主表面。不创建桌面窗口，也不捕获桌面或原生控件。

GPU 帧导出可加 `--sample-time <seconds>`（`0..5`，默认初始帧）。它设置着色器的 `TIME`，并从初始粒子状态以 60 Hz 固定步推进到 `floor(seconds × 60)`，最多 300 步；不播放脚本、动作、属性或姿态片段。关节绑定仍取初始姿态。

例如，`skyShader`、`fogShader`、`particleShader`、`textureBlitShader` 表示这个 Player **编译时**包含相应的 Vulkan 宿主。仅 OpenGL 的 Player 会在 `--check-manifest` 阶段拒绝用到这些宿主的包；包含 Vulkan 的 Player 不必创建 GPU 设备就能检查同一个包。实际设备是否可用要到渲染时才能确定。

`particleSources` 另表示能读取当前场景已提交的关节姿态，给粒子着色器提供 `EMISSION_TRANSFORM` 与 `EMITTER_VELOCITY`；带 `source` 的工程封装要求此能力。静态离屏导出读取初始姿态，速度为零。

## 独立桌宠：登录时启动

登录启动默认关闭。先把成品放到固定位置。Windows 下双击可信成品的 `domiro-player.exe` 即可独立启动，它读取同目录的 `app.manifest.json`；也可在 PowerShell 用 `.\app\domiro-player.exe --standalone .\app\app.manifest.json` 指定清单。登录快捷方式同样直达 Player，不会打开终端。`startup-settings.cmd` 只打开**独立的交互设置窗口**，不会启动桌宠。Linux 的 `launch.sh` 直接执行 Player，登录项使用 `Terminal=false`。独立启动无需 Agent 或另装 CLI；普通 `domiro run` 和查看 Run 不会修改登录项。

Windows Player 是图形应用。需要在 PowerShell 等待检查或导出结果时，如上例将输出交给 `Out-Host` 或 `ConvertFrom-Json`。旧成品仍使用构建时的 Player；升级全局 CLI 不会改动已交付的文件。

1. 每个项目默认关闭。打开设置，核对项目 ID、成品路径和当前状态。对话框默认选择“取消”，取消不更改设置。项目 ID 来自 `domiro.project.json` 的 `application.id`，构建后对应清单的 `projectId`。
2. 每个开启的项目各登记一个启动项。例如给鲸鱼娘和小猫开启、不给水母开启，当前用户登录桌面时只会尝试启动鲸鱼娘和小猫。关闭其中一个不影响另一个，也不会停止正在运行的桌宠。
3. 同项目的另一份成品不会重复登记或覆盖原路径。换目录前先从原成品关闭，再到新目录开启。原目录被不同项目替换时，登录启动会因项目 ID 不匹配而拒绝运行。若旧目录已删除或使用过按目录登记的旧版，先核对目标路径，再从系统启动目录移除对应的旧 `Domiro-…` 项。

Windows 使用当前用户“启动”文件夹中的快捷方式。入口调用成品自己的 `domiro-player --startup-settings`；它只决定是否登记登录项，不是批准某一版本的代码。**登录时加载登记路径上的当时文件。** 若在同一位置换成同项目 ID 的新成品，下一次登录可执行更改后的代码。只为自己信任、写权限受控的目录开启；检查或替换代码前可先关闭登录项。

设置启用不等于应用已运行。登录后用 `domiro runs list` 找到实例，再核对 `projectId` 和 `loadedRevision`；若没有对应 Run，检查登记的路径、成品完整性和系统启动设置。关闭登录项不会结束现有 Run。

## 使用一个指定 Run

- `domiro run <built-app>` 默认 headless；`--desktop` 才请求应用窗口。`runs list` 发现当前用户的 Run，`runs status --run <id>` 查一个 Run，`runs stop --run <id>` 停这次 Run。`status` 可带 `--resources` 或成对的 `--instance <instance> --clip <clip>` 查询实际骨骼播放状态，两种不能合用。
- `domiro run --desktop` 是启动请求，就绪后返回，不持续监视进程。若 Run 退出，使用 `runs list` 重新发现；不要重用旧 Run 的执行 ID、事件游标或范围票据。
- `actions list --run <id>` 返回应用公开工具。`actions call <name> --run <id> [--args <json-object>] [--wait]` 默认用 `{}` 调用，输出一次受理结果（含 `executionId`）后退出，动作继续运行。加 `--wait` 才逐行输出本次执行的生命周期，直到终态。`actions status|cancel --run <id> --execution <execution-id>` 查询或取消指定执行。
- `domiro runs connect --run <id>` 持续双向收发；`domiro mcp --run <id>` 是固定目标的 stdio JSON-RPC 桥，不是新 Run、任意平台 API 或管理员服务。双向消息、只读/控制模式、事件订阅和重连见[连接文档](../run-connection.md)，应用内回调与公开业务事件见[事件目录](../events.md)。
- Windows `domiro run <built-app> --desktop --profile-frames <new-file>` 采集有限的帧数据（最多 8 MiB / 12000 工作组，满额只停记录）；`domiro profile frames <file> [--frames]` 读取完整组，默认汇总。覆盖 GUI/工作线程和已记录的阶段耗时，不是 GPU 硬件计时或显示器扫描。无窗口、无匹配阶段或采集未结束时，不应把缺行解释为零耗时。

### 完整示例：无头执行 `pause`

在[上方](#不开窗口先生成并核对成品)已经构建数据工程的**同一个 PowerShell** 中执行。示例只停止自己取得 ID 的实例；不要从列表批量停止其他 Run。

```powershell
$started = domiro run $app | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or -not $started.runId) { throw '未取得 Run ID' }
$run = $started.runId
try {
  domiro runs status --run $run
  domiro actions list --run $run
  domiro actions call pause --run $run --wait
  if ($LASTEXITCODE -ne 0) { throw 'pause 未完成' }
} finally {
  domiro runs stop --run $run
}
```

预期 `kind` 为 `headless`，工具表包含 `pause`，stdout 的动作流从 `started` 到 `completed`。中间 `ongoing` 没有固定条数。先停止 Run，再清理本例创建的成品目录。只需受理回执时去掉 `--wait`，保存返回的 `executionId`；旧 `--no-wait` 已移除。[状态查询、取消与断线恢复](../run-connection.md#一次动作与一次播放)。

## 直接执行、完整性和权限

构建、源工程预览、单帧渲染、反射烘焙、`domiro run` 和 Player 独立启动都直接使用指定工程或成品。JS/TS、C/C++ 与着色器不再要求源码或成品批准记录，也不需要传清单摘要才能执行。**只构建和运行来源可信的工程或应用。** C/C++ 模块随宿主进程以当前系统用户的权限执行，Domiro 的模块能力声明不是 OS 沙箱；GPU 渲染也会把应用的 shader 提交给驱动。

- **完整性校验仍生效。** 路径边界、清单和资源内容摘要、模块 ABI 与绑定均继续检查。摘要用来发现内容不匹配，不证明发布者身份或代码安全。`config` 查询、`scene inspect` 和 `--check-manifest` 不执行应用行为；`scene inspect` 可调用着色器前端解析和反射源码，不把 shader 交给 GPU。
- **桌面与无头能力不变。** 普通 `domiro run <app>` 使用无头 Host；仅使用无头能力的 JS/TS 或 C/C++ 模块可直接运行。声明本地面板事件、文字搜索或投影等桌面能力时，须使用 `domiro run <app> --desktop` 或独立 Player。
- **应用能力和事件票据不变。** 每个模块仍只能通过声明的框架接口读写指定对象、调用动作和收发事件。对外范围票据仍按 [Run 连接规则](../run-connection.md)签发和撤销，只读且限范围，不授予代码执行、工具调用或成品写权限。

`behavior preview [--project <root>]` 会执行作者行为，不是静态分析；`behavior build --output <new-dir> [--project <root>]` 只构建行为产物，不代替 `domiro build`。见[行为 SDK](behavior.md)。

**实现入口**：[CLI 分发](../../cli/domiro.ts)、[Run 命令](../../cli/run-control.ts)、[MCP 桥](../../cli/mcp.ts)、[Player 命令行](../../player/main.cpp)。
