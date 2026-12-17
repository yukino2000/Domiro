# 资产、渲染与角色

已拿到 GLB 或 glTF？从[完整导入与交付练习](../guides/assets.md)开始，再回这里查字段。文件中的路径以工程根为基准，实例、网格源顶点和面角分别有自己的身份。

## 从场景引用可编辑网格

工程只读取二进制 `.mesh`。从新版仓库根目录执行 `bun cli/domiro.ts mesh inspect <file.mesh>`，可查看下表中的 `domiro.mesh/1` 编辑对象。下文 JSON 片段表示字段结构，不能直接写入 `.mesh`。场景、模型、材质等配置仍用 JSON。`scene inspect` 展示的是派生的休止几何，不替代源网格检查。

**迁移旧工程**：保留原件，在新版仓库根目录运行 `bun scripts/migrate-mesh.ts <旧工程根> --output <新工程根>`。目标须在源目录外、父目录已存在且目标尚不存在。脚本一次性转换旧版 `.mesh.json` 和相应配置引用，不是 CLI 读取旧文件的回退。检查行为源码等处手写的网格路径，再运行 `bun cli/domiro.ts scene inspect --project <新工程根>`。旧 CLI 不能读取新工程。

| 文件 | 作者结构 |
|---|---|
| `domiro.scene/1` | `{format,instances,lights?,environment?,bakedGI?,particles?,fogVolumes?}`。每实例 `{id,model,parent?,transform?,renderLayers?,castShadow?,receiveShadow?,bakedGI?,instanceCustom?}`；`model` 是工程相对路径，不是实例 ID。多个实例可复用同一模型；`instanceCustom` 是供 [spatial `INSTANCE_CUSTOM`](shader-spatial.md#顶点通道与实例数据) 读取的四个有限 binary32 分量，省略为零。`parent` 引用同场景实例 ID，根省略；有层级时最多 4096 个实例、父链最多 128 层，拒绝循环。 |
| `domiro.model/1` | `{format,meshes:[path,…]}`，同一模型不重复引用同一实际 mesh 文件。 |
| `domiro.mesh/1` | `{format,vertices,faces?,primitive?,material?}`。顶点 `{id,position,weights?,morphs?,morphNormals?,color?,custom0?,…,custom3?}`，点为有限 XYZ，`weights` 是关节→非负数，`morphs` 与 `morphNormals` 分别保存位置与法线的 Vec3 **增量**。默认 `primitive:"triangles"`，此时必须填写 `faces`。面 `{id,corners,material?}`，角 `{vertex,uv,uv2?,normal?}` 可另覆写顶点通道；每面至少三个不同点，须简单、共面、非退化。法线非零并归一，`uv2`/`normal` 各自同面全有或全无；lightmap 的面必须提供 `uv2`。 |

模型局部 `position` 与世界空间镜头、灯光都用右手 XYZ（Y 向上）。作者 `transform` 可用 `translation`、XYZW 四元数 `rotation`、正的逐轴 `scale`；层级会组合这些变换。`uv` 和 `uv2` 写在面角，保留 UV 接缝；两者原点都是左上。`uv2` 只是独立的第二套坐标，不保证满足光照烘焙所需的非重叠和边距条件。

### 空间着色器顶点通道

网格顶点及三角面的角点均可独立提供 `color`、`custom0`、`custom1`、`custom2`、`custom3`。例如：

```json
{"id":"tail-tip","position":[0,0,1],"color":[1,0,0,0.5],"custom0":[0.8,0,0,0],"custom1":[0,0.2,0,0]}
```

`color` 是线性 RGBA（四个有限数，范围 `[0,1]`），省略时为 `[1,1,1,1]`。每个 `customN` 是独立的有符号有限 binary32 `vec4`，省略时为 `[0,0,0,0]`。角点上提供的字段只覆盖该角对应顶点的同名字段，因此相邻面可共享位置和蒙皮权重，同时保留不同的通道值。点网格只读取顶点字段。

这些数据与网格角点一同封存，不是材质参数、每实例数据或纹理。内建材质默认不读取顶点色。设置 `vertexColorAsAlbedo: true` 后，线性顶点 RGBA 与基色因子、基色贴图相乘，透明度仍由材质的 Alpha 模式处理。若换用读取顶点通道的材质，需要重新打包。

`primitive:"points"` 对每个作者顶点 ID 绘制一个点，不读取面角或面材质；可用网格级 `material` 选材质。可保留 `faces` 以便切回三角面，点阵不要求面。见 [空间 shader 点阵](shader-spatial.md#模型顶点点阵)。

场景是右手、Y 向上。`transform:{translation?,rotation?,scale?}` 默认零平移、单位旋转/倍率；四元数 `[x,y,z,w]` 非零并归一化，缩放严格正，不接受任意矩阵。父世界 × 子局部得到子世界变换。检查输出的世界 `transform` 和子 `localTransform` 是 3×4 行主矩阵，不是作者输入。`scene inspect` 返回 `projectId,scene,coordinateSystem,pose,counts,instances,models,meshes` 及存在的材质、灯、天空、粒子和雾反射；几何计数按独立 mesh 汇总而非实际展开实例。它不采样骨骼姿态，不等价于打包或 Player 检查。

## 材质、纹理和灯

`domiro.material/1` 只有 `format` 是共同必填；以下材质路径引用按工程根解析。

| 用途 | 字段与约束 |
|---|---|
| 内建基色/贴图 | `baseColorFactor` 为线性 RGBA `[0,1]`，默认 `[1,1,1,1]`；`baseTexture` 用 `uv`（基色 RGB 按 sRGB），`lightmap` 用 `uv2`（线性）。源为无色表、左上原点 24/32 位真彩 TGA，原始像素（类型 2）或逐行无损 RLE（类型 10，每包 1–128 个像素，不跨行），边长 ≤8192。场景纹理总预算按解码后计 67,108,864 像素；按相机驻留等仍有各自的限制。 |
| 内建顶点色 | `vertexColorAsAlbedo` 默认 `false`。启用后，`baseColor` 也包含插值顶点色。例如贴图为白、基色因子为 `[1,1,1,1]`、线性顶点色为 `[0.25,0,0,0.5]`，无光照 `opaque` 材质在标准 sRGB 显示下输出约 `[137,0,0,255]`，不会因顶点 Alpha 而半透明。自写 `spatial` 则直接读 `COLOR`，不要另配此字段。 |
| 透明度 | `alphaMode`: `opaque`（默认）、`blend`、`mask`；`alphaCutoff` 仅 `mask`，默认 0.5，非负有限 binary32，可以 >1。`material.opacity` 只写已绘制的混合材质。 |
| 基色采样 | `baseSampler:{wrapS,wrapT,magFilter,minFilter}` 仅有 `baseTexture` 时允许，四键全填；wrap 为 `repeat/mirroredRepeat/clampToEdge`，mag 为 `nearest/linear`，min 另可为 `nearestMipmapNearest/linearMipmapNearest/nearestMipmapLinear/linearMipmapLinear`。 |
| 基色纹理按相机驻留 | 可选 `baseTextureResidency:"camera"`：仅内建 `opaque` 三角形材质的静态 `baseTexture`，每轴 ≤2048、单场景至多 32 份不同内容，仍受场景纹理总预算约束。 |
| 普通材质表面 | `normalTexture` 为 UV0 切线空间法线贴图，按线性数据读取同格式静态 TGA；`normalScale` 仅有贴图时可填，范围 `[0,1]`、默认 `1`。`anisotropy` 范围 `[-1,1]`、默认 `0`；`anisotropyFlow` 为两个有限分量组成的非零方向，默认 `[1,0]`；各向异性 `roughness` 范围 `[0,1]`、默认 `0.4`。`clearcoat` 与 `clearcoatRoughness` 范围均为 `[0,1]`，默认分别为 `0`、`0.5`。全省略时保留原有着色。 |
| 薄层透射 | 仅不透明的普通材质可设 `transmittance:{color,depth,amount?,boost?}`。`color` 是线性 RGB `[0,1]`；`depth` 是正的吸收距离（世界单位）；`amount` `[0,1]` 默认 `1`，`boost` `[0,1]` 默认 `0`。从已启用的灯的阴影深度推导光路长度：薄处受背光时更亮，厚处吸收更多，不修改透明度、场景深度、轮廓或拾取；无阴影样本时按 Godot 回退为基本无透射。 |
| 卡通分档与边线 | `toonRamp:[{threshold,color}]` 1–8 档，阈值在 `[-1,1]`、首项 -1、转 binary32 后严格递增。`toonOutline:{thickness,color}`（`0<thickness<=1` 世界单位）；`toonInteriorInk:{widthPx,color,creaseDegrees?,materialBoundary?}`（`widthPx` 0.5–16 px，折角 1–179°；材质边界默认 false，至少启用一项边条件）。两种边线仅 opaque；颜色为线性 RGB `[0,1]`。 |
| 内建片元图 | `fragment:{nodes,output}`；1–16 个独特 ASCII 标识符节点（ID ≤64），输入引用前项。`baseColor/directLight/bakedLight/normal` 无附加字段；`constant{value}` 为 RGB；`add/mul{a,b}`、`mix{a,b,t}`、`clamp{a}`。`output` 引用节点 ID。不是任意 PBR/GLSL 图。 |
| Godot `spatial` | `{format,shader,uniforms?}`；不能同时写上面的内建材质/纹理/混合字段。`uniforms` 是共享局部参数，不可覆盖实例或全局声明。`materialUniformOverrides:[{instance,material,uniforms},…]` 写在工程根（1–4096 条），对实际使用该材质的实例覆写已声明的 `instance uniform`；其他实例不受影响。 |

例如，`uniform sampler2D fabric : source_color;` 对应材质文件中的 `"uniforms":{"fabric":"textures/fabric.tga"}`。一份 spatial 着色器最多绑定 4 个独立纹理；颜色贴图用 `source_color`，线性数据贴图省略它。采样器能在 `fragment()` 和 `light()` 里读取，不是动画可以插值的数字。详见[着色器兼容与采样约束](../project.md#godot-着色器)。

Godot `spatial` 的 `hint_normal` 以线性数据采样。`NORMAL_MAP`／`NORMAL_MAP_DEPTH` 与 `ANISOTROPY`／`ANISOTROPY_FLOW` 共用从已绘制位置与 UV 导数重建的切线框架（含镜像 UV；不导入 Godot 网格的 MikkTSpace 切线）；`CLEARCOAT`／`CLEARCOAT_ROUGHNESS` 是独立的上层高光，不改变各向异性底层的粗糙度。透明度和拾取不读这些着色结果。

不透明默认光照可同时写 `SSS_STRENGTH`、`SSS_TRANSMITTANCE_COLOR`、`SSS_TRANSMITTANCE_DEPTH`（可选 `SSS_TRANSMITTANCE_BOOST`）。这只运行 Godot 4.8 RC Forward+ 的直接光通用透射曲线，不运行屏幕空间 SSS、皮肤专用多高斯模式、玻璃折射或体积传输；也不是对 Godot Mobile 中 SSS 的支持声明。不与 `light()`、`unshaded` 或 `ALPHA` 组合。

### 何时启用按相机驻留

普通 `baseSampler.minFilter` 控制**怎样采样**，不改变纹理实际分配。`baseTextureResidency:"camera"` 才让 Player 按当前世界几何、UV0 和可见相机的投影像素估计**要保留哪些 mip**。Vulkan 和 OpenGL 都从实际小尺寸纹理开始：新出现时最多先装入最长边 64 像素的级别及以下；随渲染帧逐级补细。缩远可以缩小图像，所有相关视图都不再需要时释放图像。相机遮罩参与估算，但不探测遮挡，也不读取 shader 的 `STREAMING_LOD`。每个显示视图有自己的计划和 GPU 缓存；其离屏相机输出共享一个独立的生产端缓存，由所有输出的最细需求决定。

每渲染帧每缓存最多替换一份已驻留纹理或装入一批小尺寸初始级别。因此近景刚切入、重置后或只渲染一张离线图时可能较模糊；省略该字段可保留原有立即装载和画质。打包产物含完整的、按摘要校验的 TGA；装载时解码并在 CPU 上保留 mip 数据以便后续补齐，渲染阶段不重开作者文件，而且磁盘体积和 CPU 内存不会随 GPU 图像缩小。驻留字节计数只统计当前实际图像各级的 RGBA 像素载荷，不是驱动显存用量（不含对齐、临时上传和替换峰值）。

内建材质的这项配置不会流送法线、光照贴图、点/粒子材质、可写纹理或相机输出本身。同一内容同时绑定普通和按相机驻留的材质时，文件可共用，GPU 分配不会互相降级。另见[着色器反馈与驻留采样器](shader-spatial.md#着色器请求纹理清晰度)。

### 场景灯光与阴影选择

`lights` 最多 8 盏；省略使用默认灯，`[]` 表示无灯。每盏灯必填 `{id,type}`：ID 在同一灯数组内唯一、区分大小写，UTF-8 最多 256 字节，无首尾空白和 ASCII 控制字符。共用可选字段：`color` 为线性 RGB（各分量 `[0,1]`，默认 `[1,1,1]`），`intensity` 为非负有限 binary32（默认 `1`），`shadows` 为布尔（默认 `false`）。

| `type` | 必填 | 仅本类型允许的可选字段 |
|---|---|---|
| `directional` | 非零 `direction`，由表面指向光源 | `angularDiameterDegrees` 完整角直径，`[0,90]`，默认 `0`；Vulkan 天空 `LIGHTn_SIZE` 读取弧度。 |
| `omni` | 世界空间 `position` | `range` 影响距离（至少 `0.001` 世界单位，默认 `5`）；`decay` 距离衰减指数（`[-4,4]`，默认 `1`）。 |
| `spot` | 世界空间 `position`；非零 `direction` 沿发射轴 | 同 `omni` 的 `range`／`decay`；`spotAngleDegrees` 为半角（`(0,89]`，默认 `45`）；`spotAttenuation` 为正数（默认 `1`，其倒数须可表示为有限 binary32）。 |

向量为 XYZ；位置转换为 binary32，非零分量不能下溢为零。方向会归一化。每个实例独立设置 `castShadow`（投射）和 `receiveShadow`（接收），两者默认 `false`。方向阴影由工程 `rendering.directionalShadows` 启用；全向和聚光灯须设 `shadows:true`。体积雾、普通阴影和[逐顶点照明](shader-spatial.md#render_mode-与-stencil)各有不同的用光规则；不要假定不透明材质的阴影路径能原样用于混合 `ALPHA`。只改作者文件，生成的场景记录由打包器管理。

用[属性轨道](actions.md#用通用属性写运动)或获得明确授权的脚本访问 `{light:"灯光 ID",property:"position"|"direction"}`；属性须适用于灯类型。主视图与离屏相机采样同一帧已提交的灯光位置和方向，相机可以另选环境／曝光。相机和画质配置参见[工程参考](project.md)。

### 着色器不是编辑器或通用 Godot 场景

`.gdshader` 与 `.shader` 是同一种语言的两个文件后缀。**构建时**，Domiro 用 Godot 4.8 的着色器语言前端解析、检查并生成代码；项目中声明的宿主必须与文件内的 `shader_type` 相符。**发布时**，成品只需 Domiro Player、清单和编译好的着色器及其资源；不分发 Godot 引擎、编辑器或着色器编译工具。

内置变量由 Domiro 的实际绘制阶段提供。例如 `spatial` 的 `UV` 来自网格，`MODEL_MATRIX` 来自正在绘制的模型实例。能识别 Godot 语法不代表每个阶段、内置变量或渲染模式都已实现；没有对应数据或当前后端不支持时会报错。具体能力见[着色器兼容表](../project.md#godot-着色器)；静态检查和实际执行的区别见[CLI 参考](cli.md#直接执行完整性和权限)。

| 宿主 | 资源声明 |
|---|---|
| `spatial` | 材质 `shader`（见上表），Vulkan/OpenGL；空间自定义光照、ALPHA、`vertex()` 与方向阴影/TAA 有组合限制。 |
| `canvas_item` | [主视口四边形或面板容器背景](panel.md#用-canvasitem-着色)。主视口在 Vulkan 或 OpenGL 上支持 `light()`；原生面板仅用 Windows Vulkan，不接收主视口灯光。 |
| `particles` | `scene.particles` 最多 8 个发射器。`amount` 为 1–512，`lifetime` 为 `1/60..60` 秒。可用 `source:{instance,mesh,joint}` 绑定已提交的 CPU 关节，`position`、`rotation`、`scale` 此时相对关节；无源时为世界 TRS。还可配置 `amountRatio`、`interpolateToEnd`、`draw:{image\|model\|mesh}`、`trail:{length,width,material?}`、碰撞、吸引力及子发射。仅 Vulkan；[拖尾材质与其他约束](shader-particles.md#实例绘制和连贯拖尾)。 |
| `sky` | 场景 `environment:{sky:{shader,uniforms?}}`。Vulkan 支持天空背景，也可用同一天空照亮启用了环境光的不透明 `spatial` 材质；不作用于旧式材质。见[天空示例](../../examples/authored-sky/)。 |
| 静态房间反射 | 场景 `environment.reflectionProbes`，使用事先烘焙并封存的本地镜面辐亮度；仅 Vulkan。见[静态房间反射](#静态房间反射)。 |
| 烘焙漫反射 GI | 场景 `bakedGI` 和逐实例 `bakedGI`；普通 `domiro build` 计算静态 UV2 图及可选移动采样格，仅 Vulkan。见[烘焙漫反射 GI](#烘焙漫反射-gi)。 |
| `fog` | 场景 `fogVolumes`（最多 8 个，形状、深度、范围详见[体积雾](../fog.md)），仅 Vulkan。支持不透明、遮罩、混合表面、GPU 粒子以及 MSAA；不能与 TAA 同场。 |
| `texture_blit` | 工程根 `textureBlits` 为 1–32 个 `{id,shader,sources,targets,rect,targetMip?,modulate?,uniforms?}`；顺序执行。输入 0–4 个 TGA，`sources:[]` 可直接用 shader 生成像素；目标 1–4 个 TGA，尺寸相同，不能重复或读写同一纹理。最多 64 个路径；`rect` 为目标零级纹理 `[x,y,w,h]` 整数像素，须在界内；可用 `targetMip` 指定写入级别，默认零级。`modulate` 为有限 RGBA 数组、默认 `[1,1,1,1]`。仅 Vulkan；[槽位、更新和纹理限制](../project.md#用-godot-shader-更新纹理)。 |

### 烘焙漫反射 GI

**场景字段片段**：`"bakedGI":{"resolution":32,"probes":{"min":[-2,0,-2],"max":[2,3,2],"dimensions":[4,4,4]}}`。`domiro build` 在构建时烘焙，不调用 Godot 编辑器、不读取桌面或相机画面，也不需要房间反射探针。固定图分辨率可选 `16`、`32`、`64`，默认 `32`；只做固定表面时省略 `probes`，给移动对象采样时网格 XYZ 尺寸各为 `2..6`。

| 逐实例 `bakedGI` | 行为 |
|---|---|
| `"static"` | 固定三角网格参与反射、遮挡和接收。每个实例使用自己的 UV2 图；须有 `[0,1]` 内不重复的 UV2，岛之间留足过滤间隔。最多 8 个固定接收实例。 |
| `"occluder"` | 只参与离线可见性射线，不反射，也不分配 UV2 图。实时 `castShadow` 仍须单独配置。 |
| `"dynamic"` | 按当前表面世界位置和法线插值六向漫反射场；不读取固定墙面的 UV2，不反射或遮挡烘焙射线；离开采样格即无此项。 |
| 省略 | 不参与；原作者 `lightmap` 不变。 |

烘焙取固定场景中可见的一次 Lambert 漫反射，发射 64 个确定性余弦方向样本并检查落点对场景灯的遮挡；包内 RGBE 保存 HDR，过滤在线性光空间执行。固定传输面合计最多 256 个三角形，另有限制总采样预算。只给普通不透明材质增加漫反射，固定反射面要求常量基色；不组合现有 `lightmap`、自定义 shader、特殊材质、镜面、纹理或发光传输。固定参与者是不可移动／变形的根实例；拍摄时的相机和运行期灯光不改变烘焙。直射、实时阴影、天空光、镜面探针保留自己的路径，不把直射再烘到图中。

这是受限的 LightmapGI（静态 UV2 与可选空间间接光探针），不是 Godot `.res` 导入、全功能编辑器光照贴图、多次反弹、SDFGI 或 VoxelGI。格子不能精确表示墙两侧的光照不连续；换灯或移动固定几何后应重新构建。显式 OpenGL 不降级。

### 静态房间反射

先从一个已封存的静态 3D 场景显式烘焙六面视图（见[命令参考](cli.md)）。烘焙采集的是 Vulkan 色调映射前的线性 FP16 辐亮度，不是屏幕或应用窗口；产物是 64×512 的 RGBE `.tga`，Alpha 字节存指数而非透明度。不要用图片编辑器转色、重采样或重存。每个房间从能代表该房间的原点烘焙；运动物体不应放进烘焙源，运行时不会更新或重拍。

**PowerShell 命令模板**：`$bakeManifest` 指向独立静态源成品的 `app.manifest.json`，且清单有 `renderScene`；`$atlas` 指向一个尚不存在的输出文件。坐标是世界位置，不是关卡 ID 或相机 ID。

```powershell
domiro bake reflection --app $bakeManifest --origin '0,1.5,-2' --output $atlas
```

采集会执行成品的着色器，只用来源可信的静态成品。把图集放进接收项目，例如 `bakes/hall.tga`。下面是**场景字段片段**；将 `environment` 合并到原场景，不要替换掉 `format`、`instances` 或已有 `environment.sky`。

```json
{
  "environment": {
    "reflectionProbes": [
      {"id":"hall","min":[-6,-1,-4],"max":[0,4,4],"radiance":"bakes/hall.tga"},
      {"id":"studio","min":[0,-1,-4],"max":[6,4,4],"radiance":"bakes/studio.tga"}
    ]
  }
}
```

最多四个具名探针。每个装入不可变封存资源、选择使用世界坐标的闭合包围盒。当前网格实例的原点（包含父级变换）决定整件物体用哪份反射；共面边界、重叠都由声明顺序最先匹配的一项获胜。盒外仍使用当前相机原有的天空镜面反射；无天空则不增加默认项。探针按材质粗糙度为启用环境光的不透明 `spatial` 提供预滤波镜面辐亮度；不改天空背景、漫反射 GI、直射灯、投影、拾取或碰撞。没有局部视差校正、探针混合、动态采集、区域灯、普通卡通材质或粒子显示模型支持。

成品使用 `DOMIRO_SCENE 15` 或更新版本；不分发作者源或烘焙工具。显式选择 WGL 会被拒绝。无探针场景不创建本地辐亮度图集，不进行采集或图集上传。烘焙源不能包含其它探针、粒子、相机纹理/相机驻留纹理或纹理更新通道；对于实时角色和室内灯动画，先用单独的静态场景表示待封存的状态。

实机复验：[房间反射脚本](../../scripts/room-reflection-smoke.ts)接受 `PLAYER PROBE GODOT_DIR GLSLANG_DIR`；原生 probe 构建目标为 `domiro-room-reflection-probe`。脚本先捕捉两处实际发光墙面，再删除源项目，用同一镜面材质检验跨房间、重叠边界、粗糙度、盒外天空、独立直射灯和运动物体，并对照完全没有探针的封存包。

可绑／可动画的 uniform 类型包括 `float`/`vecN`/`matN`（有限 binary32）、`bool`/`bvecN`（JSON `true`/`false`）、`int`/`ivecN`（有符号 32 位整数）和 `uint`/`uvecN`（无符号 32 位整数），`N` 为 2、3、4。工程 `shaderGlobals:{name:{type,value}}` 为 1–128 个匹配声明的 Run 初值，不能作为局部覆写。每个程序最多 16 个 16 字节槽；标量和向量占一槽，矩阵每列一槽。普通矩阵 uniform 没有显式初值时为单位矩阵；Godot 禁止 `instance uniform` 矩阵。uniform 数组不受支持，纹理采样绑定不是可动画属性。详见[属性轨道](actions.md#用通用属性写运动)。

每个粒子发射器可声明最多 32 个静态世界空间 `colliders`：`{shape:"sphere",radius,position?,rotation?,scale?}` 或 `{shape:"box",halfExtents,position?,rotation?,scale?}`。`rotation` 是非零 XYZW 四元数，编译时归一化；缩放各轴为正。球使用三轴平均缩放，盒半尺寸先逐轴乘缩放再旋转。粒子接触半径 `collisionRadius` 默认 `0.01`、范围 `[0,128]`，不等于绘制 `size`；`collision_use_scale` 使其乘当前粒子变换三个基向量长度的平均值。在 `start()` 初始化或常规速度积分之后、`process()` 之前采样接触，`process()` 读取 `COLLIDED`、世界空间 `COLLISION_NORMAL` 和 `COLLISION_DEPTH`；响应由着色器实现。无连续扫描检测、动态碰撞体、层/蒙版、距离场或高度场。

每个发射器可声明最多 32 个静态球或定向盒 `attractors`，几何字段和缩放规则与 `colliders` 相同。额外字段：`strength`（`[-128,128]`，默认 `1`，负值排斥）、`attenuation`（`[0,8]`，默认 `1`，衰减指数）、`directionality`（`[0,1]`，默认 `0`，由径向混合至场的负局部 Z 轴）。在 `process()` 读取本步各场叠加后的世界空间 `ATTRACTOR_FORCE`；只有着色器主动应用力时粒子才改变速度。Godot 4.8 RD 接受 `disable_force`，但不以它关闭力场输入，Domiro 保持相同语义。无纹理向量力场，见[力场示例](../../examples/shader-particle-attractors/)。

`subEmitter` 指向同一场景中另一个 `emitting:false` 的发射器；每个发射器至多指向一个目标，可以串联，但禁止成环。`start()` 或 `process()` 中的 `emit_subparticle()` 将事件提交给目标本步的 GPU 队列；未链接或超容量返回 `false`，返回 `true` 不保证存在闲置粒子槽。目标仅在闲置槽初始化粒子；未消费记录不带到下一步。`FLAG_EMIT_*` 选中值由父粒子提供，对应 `RESTART_*` 为 `false`；未选中值由子粒子在 `start()` 初始化。见[子发射器示例](../../examples/shader-particle-subemitters/)。

## 导入和编辑

`domiro import gltf <input.glb|input.gltf> <new-root>` 只收两个位置参数，生成新**作者工程**，不启动、不覆盖。一般可直接跟[完整 PowerShell 练习](../guides/assets.md#2-导入并检查)；对外部资产，先读命令输出的 `warnings`。

- **几何**：glTF 2.0、默认场景、索引 `TRIANGLES`；支持 `POSITION`、`NORMAL`、两套 UV、位置和法线 morph、骨骼 TRS 片段和线性 morph 权重。`JOINTS_0/WEIGHTS_0` 与可选的 `JOINTS_1/WEIGHTS_1` 须成对，最多 8 个影响一起归一化，不截断第二组；这不扩展着色器的四槽骨骼输入。静态节点变换烘入网格，不重建原 glTF 节点层级。多场景文件须在 glTF 内指定 `scene`，命令不接收场景编号。
- **形态法线**：目标可包含 `POSITION`、`NORMAL` 或两者。法线目标要求基础 `NORMAL`。作者顶点的 `morphNormals` 使用 `morphs` 里的同名键，每项是三分量增量，不是最终方向；只有法线改变时，对应位置增量为零。先用形态权重混合，再做骨骼变形。包含法线增量的独立姿态文件使用 `domiro.pose/2`；[索引几何成品](cli.md) 使用 `domiro.pose/3`，基础网格与渲染共用。单独检查后者时，给 `domiro-pose --asset <姿态文件>` 追加 `--geometry <同一成品的 scene.tri>`。不要混用不同成品的文件。
- **顶点色**：`COLOR_0` 为线性 `VEC3` 或 `VEC4`，支持浮点和归一化的无符号 8/16 位整数。RGB 的 Alpha 补 1。导入器只对带颜色的表面开启 `vertexColorAsAlbedo`；共用材质的无色表面不会因此改变。
- **图片与材质**：非交错 8-bit RGB/RGBA PNG 转为 TGA，保留原尺寸。单文件 ≤8 MiB、单边 ≤8192，所有输入图片解码合计 ≤67,108,864 像素（32 位像素共 256 MiB，不含 mip 与解码暂存）。超限报错，不自动缩图。支持基色因子、基色贴图及部分采样器和 Alpha 模式；不导入完整 PBR 光照、相机或灯。若基色绑定 `TEXCOORD_1`，导入交换两路坐标，使基色仍从 `uv` 采样，`uv2` 不是自动烘焙展开。
- **磁盘占用**：所有网格均使用单文件 `.mesh`，按源顶点、面角属性和字段是否存在复用完全相同的角；索引与双精度二进制数组用 Zstd 无损压缩，保留多边形、接缝、权重、形态和编辑 ID。单文件解压上限 128 MiB，顶点、面、面角引用及权重和形态条目合计最多 400 万。导入自动对可压缩的纹理使用逐行 RLE，大块同色区域收益最大。打包已有工程时，普通场景 TGA 也会在压缩后更小时使用 RLE（有附加尾部数据、专用反射图集等除外）。不降低分辨率、不量化颜色，不减少解码后的像素和显存用量。成品包含独立播放器和所需资源，不需要分发整个开发目录。旧版运行时不读取类型 10，请使用同版配套工具。
- **稀疏数据**：允许上述数据用 `accessor.sparse` 覆盖部分元素。缺省底图为全零，有 `bufferView` 时以原视图为底，索引必须为严格递增且不越界的无符号 8/16/32 位整数。稀疏及无底图数据展开总预算为 64 MiB。
- **拒绝项**：JPEG、压缩 primitive、切线、多组顶点色及不支持的扩展；仅承认 `KHR_materials_unlit` 扩展。预算与 accessor／图片限制见[导入器](../../cli/import-gltf.ts)和[图片解码](../../cli/import-gltf-image.ts)。

`domiro mesh edit <file.mesh> --op <operation-json> [--output <new.mesh>]` 对一个网格施加一条操作；`domiro mesh split-edge <file.mesh> <vertex-a> <vertex-b> <t> <new-id> [--output <new.mesh>]` 是同一种分边的位置参数入口。两者省略 `--output` 时只向标准输出打印展开对象供检查；指定后写入新的二进制 `.mesh`，不覆盖、不改原网格，也不跨文件修 skin/clip。`op` 与附加字段：

| 操作 | 字段及要点 |
|---|---|
| `mesh.add_vertices` / `mesh.add_faces` | `vertices` / `faces`；校验唯一 ID 和拓扑，不隐式建点。 |
| `mesh.move` / `mesh.extrude` | `{vertices,delta}` / `{faces,delta,prefix}`；非零 Vec3 位移。 |
| `mesh.split_edge` / `mesh.cut_loop` | `{edge:[a,b],at,newVertex}` / `{edges,faces,at,prefix}`；`0<at<1`，有向边，保留各角 UV 接缝。 |
| `mesh.mirror` / `mesh.weld` | `{faces,axis,at,prefix}`（`x/y/z` 坐标平面）；`{pairs:[{keep,remove},…]}`（删除 ID 唯一，不得删除保留点）。 |
| `mesh.set_weights` | `rows:[{vertex,weights},…]`；非负且总和正时归一；`null` 清除该顶点权重。 |
| `mesh.set_morphs` | `rows:[{vertex,morphs?,morphNormals?},…]`；至少修改一个通道。位置目标填 `null` 会同时移除同名法线增量；仅在 `morphNormals` 中填 `null` 则保留位置。 |
| `mesh.smooth_weights` / `mesh.shade_by_angle` | `{vertices,strength}`（`[0,1]`，边邻混合）；`{degrees,faces?}`（`[0,180]`，缺省全选），生成各角法线。 |

## 骨骼、变形、刚体

工程 `deformation:[{instance,rig,skins,clips,restClip?,graph?,ik?},…]` 每实例至多一条。`skins:[{mesh,skin},…]` 非空且 mesh 属于该实例、不重复；`clips:{alias:path}` 中的别名用于播放或 `restClip`。加载的 rig/skin/clip 相互匹配，不能只创建同名但不相关的文件。

| 资源/功能 | 字段 |
|---|---|
| `domiro.rig/1` | `{format,id,joints:[{id,parent,rest?},…]}`；父为关节 ID 或 `null`，唯一且无环；`rest` 为可选 `translation,rotation,scale`，默认单位 TRS。 |
| `domiro.skin/1` | `{format,rig,mesh,modelFromRig,inverseBind}`；行主有限 4×4 矩阵，`inverseBind` 按关节逐一填写，`mesh`/`rig` 与绑定一致。 |
| `domiro.clip/1`、`/2` | `{format,rig,duration,tracks,morphWeights?,markers?}`；时长 `>=0` 秒，关节 `tracks[]` 为 `{joint,translation?,rotation?,scale?}`，各含独立严格递增 `[0,duration]` 的 `{time,value}`。`/2` 可另写逐通道 `interpolation`：`LINEAR/STEP/CUBICSPLINE`；cubic 至少两键，每键带同维 `inTangent,outTangent`。未写通道沿用 rest；morph 权重通道为线性标量。`markers:[{time,name}]` 至多 256，在区间内非降序，同刻不可重名。 |
| `deformation.graph` / `ik` | 图 `{initial,parameters,states,transitions}`；参数 number/boolean，状态 `{clip,loop?}`，转移 `{from,to,fade,conditions:[{parameter,op,value}]}`，fade 非负秒；`op` 为 `eq/ne/lt/le/gt/ge`，布尔只 `eq/ne`。IK 项 `{id,root,mid,tip,target?,pole?}`；直接父子三关节，rig 空间目标与极点同写或同省。 |
| `jointChains` | 1–64 项 `{instance,mesh,joints,tip?,stiffness?,gravity?,dampingPerSecond?,maxSwingRadians?,motion?}`。精确绑定变形网格，2–16 个连续且不同的真实关节；有末骨局部偏移 `tip` 时允许单骨。链和祖先每轴缩放与 1 之差不超过 `1e-4`。无需抓取；见[被动关节链、运动参考系和默认值](../animation.md#被动关节链)。 |
| `attachments` | 1–64 项 `{instance,mesh,source:{instance,mesh,joint},jointFromModel}`；目标是不同实例的唯一非空刚性网格，来源精确变形网格及实际关节。矩阵有限、非奇异，行主 3×4，模型坐标至源关节空间；与生命周期、抓取及运动写入受冲突检查。 |

### 选面抓取不等于给全局鼠标权限

`interaction:{grabs,rigs?}` 有 1–256 个 `grabs`，以及最多 64 个 `rigs`。抓取的 `{instance,mesh,face,mode}` 指确切网格出现位置和可三角化面；不能重复。`mode:"static"` 移动非变形叶实例；`mode:"rig"` 再写该 rig 中的 `body` 和 body 局部 Vec3 `point`。受到遮挡的不是可见命中；使用顶点 shader 改几何的面不能声明此抓握。

rig 为 `{instance,mesh,bodies,joints,returnSeconds?,gravity?,dampingPerSecond?}`，每变形实例最多一份，须由 rig grab 使用。`bodies` 1–128 个 `{id,joint,mass,inertia,boneFromBody?}`，质量 0 表示运动学体，惯量各轴正；`joints` 至多 256 个 `{parent,child,parentAnchor?,childAnchor?,limits}`。body 映射和 anchor 只含 `translation?/rotation?`，无缩放；limits 可选 `linear/angular` 的三个区间（`null` 或 `[lo,hi]`）或角约束 `swing/twist`，`angular` 不能与后两者混用；角以弧度计。回归时间默认 0.15 秒、`[0,10]`；重力默认 `[0,-9.81,0]`、每轴 ±1000 rig 单位/s²；阻尼默认 5、`[0,1000]` 每秒。不是任意场景物理/TCP 输入 API。

**实现入口**：[资产](../../cli/assets.ts)、[材质](../../cli/render-materials.ts)、[编辑](../../cli/mesh-authoring.ts)、[原生姿态资源](../../animation/pose_assets.cpp)、[抓取](../../player/grabs.hpp)。
