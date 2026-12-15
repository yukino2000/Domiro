# 编写着色器并驱动材质动画

这个教程用[完整示例 `examples/animated-uniform`](../../examples/animated-uniform/)给三个色块共用一个着色器：三个一起从红转绿，只有左边逐渐变暗，中间保持四分之一强度。先在 Windows PowerShell 检查源码和绑定，再构建、导出初始帧；最后可选用一个独立桌面 Run 触发动画。

需要 Domiro 的 Windows 作者工具包：同一发行版本的 `domiro`、私有 Godot 着色器前端、glslang 和配套 Player。不需要 Godot 编辑器。下面从仓库根目录运行；也可以把示例复制到自己的工作区，修改 `$project`。源码检查可解析和反射着色器，但不执行 GPU 阶段、不启动窗口。

## 1. 用 `scene inspect` 检查实际绑定

```powershell
# 让 Windows PowerShell 5.1 也能解析含中文的 CLI JSON；只影响当前会话。
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$project = (Resolve-Path .\examples\animated-uniform).Path
$inspection = domiro scene inspect --project $project | ConvertFrom-Json
if ($LASTEXITCODE -ne 0) { throw 'scene inspect failed' }
$inspection.instances | Select-Object id, model
$inspection.materials | ForEach-Object { $_.shader } | ConvertTo-Json -Depth 5
```

预期实例 ID 为 `animated`、`fixed`、`control`；材质的 `shader.mode` 为 `spatial`。反射显示 `tint` 为 `vec3`、`scope: material`、值 `[1,0,0]`；`level` 为 `float`、`scope: instance`、声明默认值 `[1]`。注意反射里的标量也用数组表示，但**作者 JSON 的 `float` 仍写数字**。材质反射不是某一实例的实时状态，也不会求 `propertyClips` 的当前采样值。

如果只是查字段名，不读取项目或编译着色器，可用 `domiro config schema 'material.uniforms.*'`。它会说明通用规则，不会报告你的着色器是否声明了某个名称。

## 2. 分开编写像素公式、初值和关键帧

以下是示例的**完整** [`swatch.gdshader`](../../examples/animated-uniform/swatch.gdshader)。改用 `.shader` 后缀时也要更新引用；语言与运行行为相同。

```glsl
shader_type spatial;
render_mode unshaded;

uniform vec3 tint = vec3(0.0, 0.0, 1.0);
instance uniform float level = 1.0;

void fragment() {
    ALBEDO = tint * level;
}
```

`spatial` 指 3D 物件表面，而不是屏幕或面板。`fragment()` 对光栅化后的片元执行；`unshaded` 让示例不依赖灯光。`level` 只改变线性 RGB；没有写 `ALPHA`，所以变暗不等于变透明，也不会让物件失去拾取覆盖。

以下是同一工程的**完整** [`swatch.material.json`](../../examples/animated-uniform/swatch.material.json)：

```json
{
  "format": "domiro.material/1",
  "shader": "swatch.gdshader",
  "uniforms": {"tint": [1, 0, 0]}
}
```

模型引用网格，网格面选择这份材质，场景的三个实例再引用同一个模型。着色器里声明的 `tint` 初值是蓝色，但材质将它覆写为红色；任何共用该材质的实例都读这个值。材质路径和源码路径均相对于项目根，不相对于引用文件自身。

下面是 [`domiro.project.json`](../../examples/animated-uniform/domiro.project.json) 的**片段**，须合并到已有项目根；不要拿来替换整个项目：

```json
{
  "materialUniformOverrides": [
    {"instance":"fixed", "material":"swatch.material.json", "uniforms":{"level":0.25}}
  ],
  "propertyClips": [{"id":"change", "duration":2, "tracks":[
    {"target":{"material":"swatch.material.json", "property":"uniforms.tint"},
     "keys":[{"time":0,"value":[1,0,0]}, {"time":2,"value":[0,1,0]}]},
    {"target":{"material":"swatch.material.json", "instance":"animated", "property":"uniforms.level"},
     "keys":[{"time":0,"value":1}, {"time":2,"value":0}]}
  ]}]
}
```

| 作用域 | 放在哪里 | 要改谁 |
|---|---|---|
| `uniform` | 材质 `uniforms`；轨道目标写 `material` 和 `property: "uniforms.<name>"` | 所有使用该**材质资源**的实例。共享源码不等于共享不同材质的值。 |
| `instance uniform` | `materialUniformOverrides`；轨道目标再加 `instance` | 指定场景实例与材质；没有覆写时读着色器声明的默认值。 |
| `global uniform` | 项目 `shaderGlobals` 提供同名同型的初值；目标写 `shaderGlobal`、`property: "value"` | 同一 Run 中实际读取此变量的着色器；不同 Run 不共享值。 |

连续数字默认线性插值；布尔和 32 位整数轨道用 `step`。向量必须有指定数量的分量；矩阵按列平铺，矩阵轨道插值的是各分量，不是旋转分解。矩阵不能声明为 `instance uniform`，纹理、采样器和 uniform 数组不能作为此动画目标。完整类型和其他宿主的轨道例子见[属性动画](../animation.md#着色器宿主与工程全局参数)、[内置函数及声明](../reference/shader-intrinsics.md#声明属性及-hint-依赖)。

**动手改一项。** 在自己的示例副本，把材质 `tint` 改为 `[0,0,1]` 再执行 `scene inspect`：休止值变蓝，着色器公式和 `level` 不变。动作开始后，首键仍是 `[1,0,0]`，因此会跳到红色；想让动作也从蓝色开始，要同时修改 `uniforms.tint` 的首键。把 `fixed` 的 `level` 改为 `0.5` 只会改变中间色块，不能通过修改共享 `tint` 达到同样效果。

## 3. 构建和离屏检查

下面直接构建到新目录，再检查清单。只构建和运行来源可信的工程；校验通过不能证明作者程序安全。`--check-manifest` 不运行应用行为或着色器。见[执行边界](../reference/cli.md#直接执行完整性和权限)。

```powershell
$app = Join-Path (Get-Location) ('animated-uniform-app-' + [guid]::NewGuid().ToString('N'))
domiro build --project $project --output $app
if ($LASTEXITCODE -ne 0) { throw 'build failed' }
$manifest = Join-Path $app 'app.manifest.json'
$player = Join-Path $app 'domiro-player.exe'
& $player --check-manifest $manifest | Out-Host
if ($LASTEXITCODE -ne 0) { throw 'manifest check failed' }
```

确认要运行这个成品后，在同一 PowerShell 会话直接导出 GPU 一帧：

```powershell
$frame = Join-Path (Get-Location) ((Split-Path $app -Leaf) + '.tga')
& $player --render-manifest $manifest --output $frame --backend gpu --gpu-backend vulkan | Out-Host
if ($LASTEXITCODE -ne 0) { throw 'render failed' }
```

示例的固定视口为 `192 × 96 DIP`：初始帧三个色块为红色，中间较暗。匹配的显卡和 Player 可把 `vulkan` 换为 `opengl` 做独立比较（另换一个未使用的输出 TGA 路径）。对比时看渲染报告中的实际 `backend`、`known_software` 与 `fallback_reason`，不要只看 `gpu info`。这条导出命令不显示桌面窗口，不截图，也不播放动作；`--sample-time` 改的是着色器时钟和粒子步进，不会推进这两条关键帧轨道。

### 可选：在独立 Run 播放

以下命令会启动窗口。确认可以启动桌面 Run 后运行，并且只对返回的 `runId` 发指令。示例的 [`change.action.json`](../../examples/animated-uniform/change.action.json) 发出 `play` 标记，工程里的 `presentation.bindings` 将它映射到 `property.play`；`mcp.tools` 暴露同名工具。不需要 JS 回调。

```powershell
$run = domiro run $app --desktop | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or -not $run.runId) { throw 'desktop Run did not start' }
domiro actions list --run $run.runId
domiro actions call change --run $run.runId --wait
# 看完后只停本次 Run：
domiro runs stop --run $run.runId
```

动作开始后三块取红色首键，两秒后共同到绿；左块降到黑（仍不透明），中块保持四分之一强度，右块保持全强度。重播从首键开始。不想开桌面时，只执行离屏步骤；初始画面本身不是关键帧播放的证据。

## 常见报错先查哪里

| 症状 | 检查和处理 |
|---|---|
| 找不到编译器／glslang，或 Player 不认识某成品能力 | 检查 `Get-Command domiro` 指向的作者包，与当前 Player 是否同版。编译器不是从任意项目文件或 Godot 编辑器中寻找的。 |
| `shader_type` 不匹配、未知阶段内建量、OpenGL 函数不兼容 | 核对选择的宿主及函数签名。用真实目标阶段检查支持范围；选择 Vulkan 启动不会跳过双后端程序的 OpenGL 封包检查。 |
| uniform 不存在／作用域或类型不匹配 | 看 `scene inspect` 反射；使用准确的名称、分量数与 JSON 类型。不要在材质 `uniforms` 写实例值或工程全局值，不要把原始贴图当自动可见的 sampler。 |
| `#include` 被拒绝 | 使用项目内 `.gdshaderinc`，相对于包含文件或用 `res://`；不得逃出项目根。更改包含文件后重新构建成品。见[语言和资源边界](../reference/shader-registry.md#先看依赖再看名字)。 |
| 摘要不符，或文件修改后画面不变 | 先查是否仍在使用旧成品。改源码后构建到新目录并核对清单；不要在生成包内替换单个封存资源。 |
| `opengl` 拒绝天空、体积雾或 GPU 粒子 | 这些宿主需要 Vulkan；不是全场景替换成 CPU 或无效果的回退。移除该功能作对照，或用支持所需能力的后端。 |

## 下一步：选数据所在的宿主

| 要写的效果 | 从这里继续 |
|---|---|
| 3D 物件表面、深度、遮挡、光照、贴图驻留 | [`spatial`](../reference/shader-spatial.md)：3D 模型的材质。需要另一台相机的画面时用有明确镜头来源的纹理；不要将当前视口取色当作系统桌面截图。 |
| 2D 四边形视觉、或原生面板容器背景 | [`canvas_item`](../reference/shader-canvas.md)：主视口与 Windows 原生节点是不同目标，支持的灯光、快照和后端不同。 |
| 随时间更新发射、碰撞或子发射 | [`particles`](../reference/shader-particles.md) 和[粒子工程](../../examples/shader-particles/)：Vulkan 的 `start()` / `process()`；需要自定义拖尾的带面时再用空间材质。 |
| 背景、太阳盘或给有环境照明的材质供光 | [`sky`](../reference/shader-sky.md) 和[天空工程](../../examples/authored-sky/)：Vulkan 的 `sky()`。 |
| 世界里的雾、球或盒中的密度和颜色 | [`fog`](../reference/shader-fog.md) 与[体积雾指南](../fog.md)：Vulkan 的 `fog()`；若只想改某个物体的雾，选空间材质的 `FOG` 或 `fog_disabled`。 |
| 生成可在后续阶段使用的纹理 | [`texture_blit`](../reference/shader-blit.md)：Vulkan 的 `blit()` 写纹理附件，不直接画主视口。 |

找不到一个 Godot 名字时，先到[阶段名称索引](../reference/shader-registry.md#名称索引上游原名)确认拼写与所属阶段，再去对应宿主页确认 Domiro 实际提供的数据、后端和组合限制。Godot 注册了名称，不代表当前 Domiro 成品支持它。
