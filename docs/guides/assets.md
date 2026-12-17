# 从 GLB 到可交付的 3D 场景

用 Windows PowerShell 把一个 GLB 导入为可编辑工程，换材质、布灯、选镜头，最后导出一帧并构建独立成品。下面的完整练习不需要 Blender、Godot 编辑器、作者脚本或着色器；需要已安装且版本匹配的 `domiro` 和 Player。导入、检查、导出和构建都不打开窗口。

请使用支持 `mesh inspect` 的新版 CLI。若本机安装的版本较旧，从新版仓库根目录运行命令，将下文的 `domiro` 替换为 `bun cli/domiro.ts`，并确保使用配套的原生工具。导入始终生成二进制 `.mesh`，即使只有一个三角形；旧工程见[迁移说明](../reference/assets.md#从场景引用可编辑网格)。

- [生成或选择输入](#1-生成或选择输入)
- [导入并检查](#2-导入并检查)
- [更换材质、灯和镜头](#3-更换材质灯和镜头)
- [导出和交付](#4-导出和交付)
- [理解坐标与纹理](#理解坐标与纹理)
- [选择光照路径](#选择光照路径)
- [从症状定位问题](#从症状定位问题)

## 1. 生成或选择输入

**完整练习，第 1 段。** 在同一个 PowerShell 会话依次执行第 1–4 段。本段只在系统临时目录下新建本练习的目录。它生成一个真实的 glTF 2.0 GLB：一个带索引、法线和基色材质的三角形；不是更名的 JSON。若已有 GLB，可跳过生成并设置 `$glbFile` 为其绝对路径；后续示例中的资源 ID 和路径要换成实际导入结果。

```powershell
$work = Join-Path ([IO.Path]::GetTempPath()) ("domiro-assets-" + [guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($work)
$glbFile = Join-Path $work 'triangle.glb'
$root = Join-Path $work 'author'
$gltf = @'
{"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":2,"material":0}]}],"materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.16,0.45,0.8,1]}}],"buffers":[{"byteLength":78}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36,"target":34962},{"buffer":0,"byteOffset":36,"byteLength":36,"target":34962},{"buffer":0,"byteOffset":72,"byteLength":6,"target":34963}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-0.6,-0.4,0],"max":[0.6,0.6,0]},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"}]}
'@
$json = [Text.Encoding]::UTF8.GetBytes($gltf.PadRight($gltf.Length + ((4 - $gltf.Length % 4) % 4)))
$writer = [IO.BinaryWriter]::new([IO.File]::Open($glbFile, [IO.FileMode]::CreateNew))
try {
    $writer.Write([uint32]0x46546C67) # glTF magic
    $writer.Write([uint32]2)
    $writer.Write([uint32](28 + $json.Length + 80))
    $writer.Write([uint32]$json.Length)
    $writer.Write([uint32]0x4E4F534A) # JSON
    $writer.Write($json)
    $writer.Write([uint32]80)
    $writer.Write([uint32]0x004E4942) # BIN
    foreach ($n in @(-0.6,-0.4,0, 0.6,-0.4,0, 0,0.6,0, 0,0,1, 0,0,1, 0,0,1)) { $writer.Write([single]$n) }
    foreach ($n in @(0,1,2,0)) { $writer.Write([uint16]$n) } # indices + alignment
} finally { $writer.Dispose() }
```

导出自己的资产时，从单场景、索引三角形、PNG 基色纹理开始。Domiro 导入的是 glTF 2.0 的子集，不是 glTF 编辑器或 Godot 场景转换器。可以保留 Blender 的稀疏形态键、形态法线和第一组顶点色。需要顶点色的表面会在导入时开启基色相乘；没有颜色的表面仍按原材质绘制。压缩几何、JPEG、切线及完整 PBR 通道不在这条导入路径；详见[导入限制](../reference/assets.md#导入和编辑)。

## 2. 导入并检查

**完整练习，第 2 段。** `$root` 必须尚不存在；不用在它里面先 `domiro init`。

```powershell
$imported = domiro import gltf $glbFile $root | ConvertFrom-Json
if ($LASTEXITCODE -ne 0) { throw 'Import failed' }
$imported.warnings
$scene = domiro scene inspect --project $root | ConvertFrom-Json
if ($LASTEXITCODE -ne 0) { throw 'Scene inspection failed' }
$scene.counts
$scene.instances | Select-Object id, model
$scene.meshes | Select-Object path, sourceVertexCount, faceCount
$scene.materials | Select-Object path, baseColorFactor
```

练习应看到 `node-0`、一个模型、一张网格、一个面、三个源顶点和一个三角形。普通 glTF 材质映射到 Domiro 的基色光照，不保留 glTF 金属粗糙度的渲染效果；不进行 glTF 单面剔除的警告也是预期。和原资产作对照时先检查这些信息，再比较渲染结果。

作者资源的引用顺序是：`domiro.project.json` → `scenes/imported.scene.json` → `models/node-0.model.json` → `meshes/node-0-primitive-0.mesh` → `materials/material-0.material.json`。资源路径从**工程根**算起，例如网格中的 `materials/material-0.material.json` 不从 `meshes/` 算起。可把一个模型放进多个实例；用于动画、相机层和交互的是**实例 ID**，不是模型路径。`scene inspect` 展开依赖和网格休止几何；面角的 UV 接缝或不同法线会让渲染顶点数大于源顶点数。同一网格被多次引用时，`counts` 的网格统计按唯一资源汇总，不是绘制次数。

## 3. 更换材质、灯和镜头

**完整练习，第 3 段。** 下列三个 JSON 都是练习对应文件的**完整替换**；不要直接覆盖已有工程的同名文件。换成不发光的暖色内建材质，将冷色补光放到左侧，再从正面设定正交镜头。

```powershell
$utf8 = [Text.UTF8Encoding]::new($false)
$materialJson = @'
{
  "format": "domiro.material/1",
  "baseColorFactor": [0.72, 0.27, 0.08, 1]
}
'@
$sceneJson = @'
{
  "format": "domiro.scene/1",
  "instances": [{"id":"node-0", "model":"models/node-0.model.json"}],
  "lights": [
    {"id":"key", "type":"directional", "direction":[0,1,2], "intensity":0.7},
    {"id":"fill", "type":"omni", "position":[-0.8,0,1.4], "range":4, "intensity":0.25, "color":[0.4,0.6,1]}
  ]
}
'@
$projectJson = @'
{
  "format": "domiro.project/1",
  "application": {"id":"domiro.asset-guide", "entryScene":"scenes/imported.scene.json"},
  "camera": {"projection":"orthographic", "eye":[0,0,3], "target":[0,0,0], "up":[0,1,0], "orthoHeight":1.8}
}
'@
[IO.File]::WriteAllText((Join-Path $root 'materials/material-0.material.json'), $materialJson, $utf8)
[IO.File]::WriteAllText((Join-Path $root 'scenes/imported.scene.json'), $sceneJson, $utf8)
[IO.File]::WriteAllText((Join-Path $root 'domiro.project.json'), $projectJson, $utf8)
domiro scene inspect --project $root | ConvertFrom-Json | Select-Object -ExpandProperty lights
if ($LASTEXITCODE -ne 0) { throw 'Edited scene inspection failed' }
```

`eye` 是镜头位置，`target` 是看向的点，不是方向；正交高度决定能看见多高的世界范围。方向灯的 `direction` 从表面指向光源，聚光灯的 `direction` 则沿光源发射轴。要把示例改成从 `[0,0,2]` 照向中心的聚光灯，向场景 `lights` 加入下面的**单个对象片段**，并相应降低其他灯的亮度：

```json
{"id":"spot", "type":"spot", "position":[0,0,2], "direction":[0,0,-1], "range":5, "spotAngleDegrees":22, "intensity":0.6}
```

`spotAngleDegrees` 是半角。只检查该灯时去掉其他灯；`lights:[]` 则显式关闭所有直射灯，省略字段会用默认灯。这张三角形没有投影的地板和遮挡物；要检查阴影，另放一个可见接收面，分别设置 `receiveShadow:true` 与 `castShadow:true`，再按灯类型[启用阴影](../reference/assets.md#场景灯光与阴影选择)。不能用加亮或压暗材质代替阴影验收。

## 4. 导出和交付

**完整练习，第 4 段。** 使用真实 GPU 导出本例。明确请求 Vulkan 以便验证实际后端；若设备仅支持 WGL，可把 `vulkan` 换成 `opengl`，但不能用 WGL 验证后面的 Vulkan 限定功能。输出路径须尚不存在。

```powershell
$frame = Join-Path $work 'triangle.tga'
$app = Join-Path $work 'app'
domiro scene render --project $root --backend gpu --gpu-backend vulkan --output $frame
if ($LASTEXITCODE -ne 0) { throw 'GPU frame export failed' }
domiro build --project $root --output $app
if ($LASTEXITCODE -ne 0) { throw 'App build failed' }
$manifest = Join-Path $app 'app.manifest.json'
& (Join-Path $app 'domiro-player.exe') --check-manifest $manifest | Out-Host
if ($LASTEXITCODE -ne 0) { throw 'Manifest check failed' }
```

渲染结果中的 `renderer` 是实际生成该帧的设备报告。TGA 中应有暖色三角形；它只包含场景画面，不包含原生控件或桌面。构建结果应含 `app.manifest.json`、`scene.tri`、本例材质路径所需的 `scene.render`，以及配套程序。`--check-manifest` 验证资源和 Player 能力，不等于设备已经绘制。改动请回到 `$root` 的作者文件，重新构建到新目录，不编辑成品中的清单或摘要。复制走所需成果后，可用 `Remove-Item -LiteralPath $work -Recurse` 清理本练习新建的目录。

**可选操作：分边，不改导入原件。** 在同一个 PowerShell 会话、清理 `$work` 之前，把原三角形的一条边从中点拆开：

```powershell
$meshFile = Join-Path $root 'meshes/node-0-primitive-0.mesh'
$splitFile = Join-Path $work 'split.mesh'
domiro mesh split-edge $meshFile v-0 v-1 0.5 midpoint --output $splitFile
if ($LASTEXITCODE -ne 0) { throw 'Split failed' }
domiro mesh inspect $splitFile | ConvertFrom-Json | Select-Object -ExpandProperty vertices | Where-Object id -eq midpoint
```

新顶点为 `midpoint`，位置 `[0,-0.4,0]`。只是写出一个待审网格；模型并未引用 `$splitFile`。审阅拓扑后，把它放入工程并修改模型的 `meshes` 路径，再运行 `scene inspect`。编辑带骨骼或 morph 的网格后，要一起核对它关联的资源，命令不会跨文件重写它们。

## 理解坐标与纹理

| 要描述的东西 | 坐标和检查办法 |
|---|---|
| 模型形状 | 右手、Y 向上的三维世界。网格 `position` 是模型局部 XYZ；实例 `transform.translation`、`rotation`（XYZW 四元数）、`scale` 与可选 `parent` 决定放置。导入器把静态 glTF 节点变换烘入网格；不要拿导入后的顶点反推原节点层级。蒙皮资源则保留绑定与姿态关系。 |
| 镜头、灯和雾 | 用世界单位，不是窗口 DIP 或像素。屏幕尺寸改了不应通过移动灯的位置补偿。`renderLayers` 和相机 `cullMask` 决定 3D 可见性和拾取，不是桌面窗口层。 |
| 基色纹理与法线图 | 网格面角 `uv` 即 UV0；`[0,0]` 是图片左上。TGA 基色 RGB 按 sRGB 解码，法线数据按线性读。接缝两侧可以引用同一个源点 ID，但定义不同的角 UV。 |
| 光照贴图 | 面角 `uv2` 与 UV0 独立，贴图存线性光。给固定物体烘焙时，把接收面展开到不重叠的 UV2 图块并留出边距；第二套 UV 存在不表示它可用于烘焙。导入通常把 `TEXCOORD_1` 带到 `uv2`；如果 glTF 基色使用 `TEXCOORD_1`，导入器会交换两路并给出警告。 |

网格和材质字段查[资产参考](../reference/assets.md)，镜头、命名视口、分辨率与画质查[工程参考](../reference/project.md)。要看分别控制多个对象的着色器工程，打开[共享与逐实例 uniform 示例](../../examples/animated-uniform/domiro.project.json)；那是另一套练习，构建和运行前先审阅源码并了解[执行边界](../reference/cli.md#直接执行完整性和权限)。

## 选择光照路径

| 想得到的结果 | 用什么 | 不会替代什么 |
|---|---|---|
| 移动灯或人物，阴影随之变化 | 直接光、独立投影／接收开关；本地灯还须显式 `shadows:true`。 | 不会自动产生反弹光或镜子中的场景。 |
| 调背景以及环境亮度 | 场景的 `environment.sky` 给出天空；工程／相机的 `environment.ambient` 选来源和强度。做纯数据工程时可先只调直射灯。 | 禁用环境光不等于隐藏天空背景。手动相机曝光在输出阶段应用，不是灯的能量。 |
| 固定墙面的色彩反弹，或让移动对象接收预烘的漫射场 | [烘焙漫反射 GI](../reference/assets.md#烘焙漫反射-gi)：入口场景配置 `bakedGI` 并明确实例角色，`domiro build` 烘焙。`static` 固定接收需要 UV2；`dynamic` 从有界空间采样格取值。 | 不做镜面反射，不重烘移动物体，不是 SDFGI 或 VoxelGI。 |
| 同一镜面材质走进两个房间，切换反射环境 | [静态房间反射](../reference/assets.md#静态房间反射)：先构建静态采集场景，再用 `domiro bake reflection` 从代表房间的位置离屏采集；把新 `.tga` 放回作者工程并声明 `environment.reflectionProbes`，重新构建。仅 Vulkan、环境光启用的不透明 `spatial`。 | 不改漫反射 GI，不是实时相机。图集是线性 RGBE 数据，不能按普通 sRGB 图片编辑。无探针命中保留原来的镜面环境。 |

两种烘焙独立。比如工作室固定红墙的漫反射串色用 GI；金属件进入走廊后把工作室反射切换为走廊反射，用房间探针。先分别验收，再组合。采集命令及静态场景限制见[交付参考](../reference/cli.md#检查输出构建)。需要单独为另一个镜头采样画面时，用[命名相机纹理](../project.md#在材质中读取命名相机)，不要用反射探针模拟监视器。

## 从症状定位问题

| 现象 | 先检查 |
|---|---|
| 导入拒绝某个 accessor、primitive 或图片 | 从错误给出的节点/属性开始，在建模器重导为索引三角形和受支持格式。不要手删报错字段却继续使用已经不匹配的索引或 UV。 |
| 导入成功但材质和建模器不同 | 读 `warnings`，核对选择的是内建基色还是自己接入的 `spatial` 材质。默认导入没有 glTF PBR、灯或相机。 |
| 图像空、画面只剩一角 | 用 `scene inspect` 查三角形、实例、模型变换；检查 `eye` / `target`、裁剪范围和可见层。能在路径目录中查到字段不表示当前值合法。 |
| 基色纹理偏暗、光照贴图错位 | 查颜色空间、UV 接缝、导入时是否交换了 UV 通道，以及 UV2 是否适合光照图展开。不要用曝光补偿写错的线性数据。 |
| `CPU` 或 OpenGL 拒绝渲染 | 内建材质和灯需要 GPU；作者天空、雾、GI 与探针等受具体后端限制。用 `domiro gpu info --gpu-backend vulkan` 查设备，再用实际导出报告确认。不要把切换精简场景后的结果当成原效果。 |
| `scene inspect` 找到了资源，构建仍拒绝 | Inspect 不执行应用或绘制。构建还要验证完整依赖、编译着色器并检查后端组合；按原始报错定位文件和字段。 |
| 输出已存在 | 使用新路径，或确认并处理你自己的旧输出。导入、导出、构建默认不覆盖。 |

下一步：[作者文件速查](../project.md) · [体积雾教程](../fog.md) · [CLI 与交付](../reference/cli.md) · [框架 API 参考](../reference/README.md)。
