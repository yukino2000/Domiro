# 体积雾：FogVolume 着色器

在入口场景（`application.entryScene` 引用的 `domiro.scene/1` 文件）写 `fogVolumes`，不是写在项目根对象或模型材质上。每个体积明确绑定一份项目根目录内的 `.gdshader` 或 `.shader` 源文件，使用同一套 Godot 4.8 编译器。多体积可以复用同一着色器，但各自保有 uniform 值；重叠体积也可以使用不同着色器。

如果还没有可导出的场景，先完成[资产导入与交付练习](guides/assets.md)，保留它的作者工程 `$root`。本教程的 JSON 是往现有文件添加的片段，shader 是完整文件。需要只改一件物体的雾，而不是场景里的一片体积？选[逐材质 `FOG` 或 `fog_disabled`](reference/shader-spatial.md#逐材质雾)。

**场景 JSON 字段片段。** 将下面对象的 `fogVolumes` 字段合入现有场景，与 `instances` 同级。保留原有场景内容：

```json
{
  "fogVolumes": [
    { "id": "mist", "shape": "ellipsoid", "position": [0, 0.5, -1], "size": [4, 2, 3],
      "rotation": [0, 0, 0.3826834324, 0.9238795325],
      "shader": "mist.gdshader", "uniforms": { "density": 0.35 } }
  ]
}
```

**完整 shader 文件。** 在工程根保存 `mist.gdshader`；也可以用 `.shader`，但场景路径要一起改。

```glsl
shader_type fog;
uniform float density = 0.25;
void fog() {
    DENSITY = density * (1.0 - smoothstep(0.15, 0.8, UVW.y));
    ALBEDO = vec3(0.35, 0.55, 0.75);
    EMISSION = vec3(0.0, 0.03, 0.08);
}
```

| 场景字段 | 含义和限制 |
|---|---|
| `fogVolumes` | 可省略，或列出最多 8 个体积。 `[]` 不启用雾宿主。 |
| `id` | 必填；同一场景内唯一，1–96 个 ASCII 字符：字母、数字、`.`、`_`、`:`、`-`。 |
| `shape` | `box`（默认）、`ellipsoid`、`cylinder`、`cone`、`world`。圆柱和圆锥用 Y 为高轴，圆形截面取 X/Z 两轴中较短半径；`world` 覆盖相机雾采样区。 |
| `position`、`size` | 分别为世界中心（默认 `[0,0,0]`）和旋转前的局部全宽/高/深（默认 `[2,2,2]`），右手、Y 向上，世界单位。有限 binary32，位置分量 `[-4096,4096]`，尺寸分量 `[0.01,4096]`。`world` 的两组值作为 shader 输入，不裁剪范围。 |
| `rotation` | 围绕 `position` 的局部到世界旋转，单位四元数 `[x,y,z,w]`；默认 `[0,0,0,1]`。分量为有限 binary32，长度容差 `1e-5`，通过校验后归一化。只允许有限体积；`world` 不接受此字段，即使为单位旋转。 |
| `shader` | 必填；项目根相对路径，必须声明 `shader_type fog` 和 `void fog()`。不支持 fog 贴图 uniform、instance uniform、render/stencil modes。 |
| `uniforms` | 可选；按已声明的 `float`/`vecN`/`matN`、`bool`/`bvecN`、`int`/`ivecN` 或 `uint`/`uvecN` 覆盖体积值（`N` 为 2、3、4）。可通过 `shaderGlobals` 设置同类型的 `global uniform`；不能在体积内覆盖全局值。每程序最多 16 槽，矩阵每列占一槽。 |

可读输入：`TIME` 是 Run 秒时钟（3600 秒回绕；单帧导出从 0 开始）；`WORLD_POSITION` 是采样点世界坐标，不因雾体旋转而变换，`OBJECT_POSITION` 为体积世界中心，`SIZE` 是局部全尺寸。有限体积先对采样点作逆旋转，再计算 `[0,1]` 的局部 `UVW` 和有符号距离 `SDF`；后者在形状内部为负。`world` 的 `UVW` 仍是归一化视锥坐标，`SDF` 为 `-1`。未读取 `SDF` 时，宿主按形状向内在 `0.1` 个世界单位内平滑削减密度；读了 `SDF` 就由 shader 决定形状蒙版，但仍裁剪到旋转后的局部包围盒。三项输出 `DENSITY`、`ALBEDO`、`EMISSION` 初始为零；仅输出颜色而不提供有效密度不会出现雾。负密度可从重叠体积中扣除密度。

以下是一个 `propertyClips[].tracks[]` **轨道对象片段**，不是完整工程文件。用 `{ "fogVolume": "mist", "property": "uniforms.density" }` 指定上述体积的参数。两秒内从 `0.35` 淡至零，不改变共用这个 shader 的其他体积；用 [普通 `property.play`](animation.md) 播放所在片段。

```json
{"target":{"fogVolume":"mist","property":"uniforms.density"},
 "keys":[{"time":0,"value":0.35},{"time":2,"value":0}]}
```

## 检查与离屏导出

下面是**已有工程的命令片段**。`$root` 指向作者工程；`$cache` 和 `$frame` 分别是此次验证的缓存目录和新 `.tga` 路径。检查可调用着色器前端做反射，缓存会编译和封包；两者都不执行 GPU 着色，也不启动桌面。

```powershell
domiro config schema 'scene.fogVolumes[].rotation'
domiro scene inspect --project $root
domiro scene cache --project $root --output $cache
```

确认 `inspect` 的 `fogVolumes` 里有 `mist`，反射出的 `density` 为 `float`。缓存用于核对构建产物，不是导出前置条件。对已审阅的场景直接执行下面的 GPU 导出；它会运行雾着色器，但不启动 Run：

```powershell
domiro scene render --project $root --backend gpu --gpu-backend vulkan --output $frame
```

比较缓存和导出时使用同样的项目内容与 `--profile`。静态检查与实际渲染的区别见[CLI 执行边界](reference/cli.md#直接执行完整性和权限)。

先渲染一个不加雾的对照，再加 `mist` 生成另一张图，确认近处不透明面会遮住后方的雾。若看不见雾，先查体积与镜头视线是否相交、`size` 是否误当半径、`DENSITY` 是否始终为零；然后检查 profile 是否开启 TAA、实际输出是否使用 Vulkan。shader 变量和数值范围见[体积雾参考](reference/shader-fog.md)。

## 渲染和边界

雾只在 Vulkan GPU 上执行，不回退到 OpenGL 或 CPU。主场景先写入不透明深度（含通过遮罩测试的片元），雾再沿视线积分到该深度。多重采样时逐个读取深度样本，前景挡住的样本不会被背景雾染色；四倍 MSAA 已在硬件验证。设备须支持所选采样数的深度输入附件，多重采样还要求逐样本着色。暂不支持 TAA。

混合材质、受支持的 `ALPHA` `spatial` 材质与粒子都从相机积分到各自的实际片元深度，再按表面 alpha 合成到已带雾的背景。不透明物体仍能遮挡粒子。若旧成品缺少需要的雾片元程序，用配套 CLI 从作者工程重新 `domiro build`，不要手改成品。

透明网格与粒子同场时，按三角形和活动粒子的中心深度交错绘制，后面的蓝色玻璃与前面的绿色粒子不会固定按类型分层。两者同场时，模拟步改变才从 GPU 读回每个槽的中心及活动标志；单独绘制粒子不产生这次读回。这不是逐像素无序透明，相交的面仍可能有排序误差。

使用着色器天空时，sky shader 的 `render_mode disable_fog` 只阻止雾直接覆盖天空背景；它不改变不透明或混合场景表面到相机之间的雾。

若希望只有某个表面不带场景雾，使用该 `spatial` 材质的 `render_mode fog_disabled`；若要自行决定表面雾色和权重，写它的 `FOG`。这些都不是 `fog()` 的输出，也不会改变其他表面的深度、Alpha 或拾取。

相机雾深度切片为 64，最远采样到前向深度 64 世界单位（也受相机 `far` 限制）；细到小于一个采样单元的体积可能无法解析。照明为固定环境分量与主方向灯颜色，不是 Godot 完整体积光照：没有局部灯散射、体积阴影、时间重投影或可编辑 Godot Environment 雾设置。雾体只支持平移、局部 `size` 和刚体旋转；不支持剪切、父节点变换或缩放 `world` 的采样范围。

构建会封存编译后的程序和体积参数。发布不包含作者 shader 源码，运行时仍核对封存内容。需要新功能时从作者工程重建。见[体积雾复验](reference/shader-fog.md#核查证据)：无源码成品对照覆盖旋转、`UVW`／`SDF`、重叠、逐样本深度及透明网格与粒子排序。
