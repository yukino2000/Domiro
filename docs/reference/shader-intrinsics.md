# Godot 着色器：内置函数与声明

从[着色器入门](../guides/shaders.md)开始，本页用于选择运算函数、uniform 类型与采样调用。`fragment()`、`LIGHT`、`RADIANCE`、`emit_subparticle()` 是阶段接口或宿主专用名字，应查[宿主与名称索引](shader-registry.md)，不从语言函数表推导支持状态。

## 查阅方法与证据口径

Domiro 构建时使用 [Godot 4.8 固定修订 `a98fd89`](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/shader_language.cpp#L2471) 的 `ShaderLanguage::builtin_func_defs`。共 **751 条重载、127 个不同名称**；包含构造器及数组成员 `length()`，两种 `length` 计一个名称。签名和重载以该表为准；附加限制在同文件的 `builtin_func_out_args`、`builtin_func_const_args`、`frag_only_func_defs`。可从与 Domiro 同级的固定源码检出复核（从 Domiro 根目录运行）：

```powershell
python -c "import re,pathlib; s=pathlib.Path('../godot/servers/rendering/shader_language.cpp').read_text(encoding='utf-8'); body=s.split('ShaderLanguage::builtin_func_defs[] = {',1)[1].split('\n};',1)[0]; a=re.findall(r'^\s*\{\s*\x22(\w+)\x22',body,re.M); print(len(a),len(set(a))); print(' '.join(dict.fromkeys(a)))"
```

判断一段代码是否可用，要分别看 **Godot 是否接受签名与阶段、Domiro 是否提供数据、封包的所有目标变体是否通过、实际驱动是否可执行**。私有前端不启用 Godot 的低端能力筛选；空间/画布封包仍会验证 GLSL 330 OpenGL 和 GLSL 450 Vulkan 的相关阶段，即使本次 Run 首选 Vulkan，封包仍检查 OpenGL 变体。Vulkan 专用宿主不走该 OpenGL 门槛。下表“后端编译通过”是代表性动态输入调用经当前 Godot 生成 GLSL、再用 glslang 检验，并非所有重载、材质组合或 GPU 的像素等价保证。另用现有离屏渲染器和 RTX 4070 Ti 的 WGL 3.3 验证了普通导数+方阵通过，并定位 `textureQueryLod` 的实际驱动差异。

**封包预检**会对实际生成的 OpenGL 330 阶段报告不可移植调用，诊断包含文件、宿主、阶段及函数名。它不检查未生成的 OpenGL 变体，也不把 `fma` 降级为乘加、把 fine/coarse 导数换成普通导数，或推算并冒充纹理 LOD。只生成 Vulkan 程序的宿主继续进行原生 GLSL 450 验证；Godot 的签名和阶段限制不变。

## 无纹理资源依赖的语言函数

| 上游名称（每名归一类） | 类型、约束及当前切口 |
| --- | --- |
| `bool` `int` `uint` `float` `bvec2` `bvec3` `bvec4` `ivec2` `ivec3` `ivec4` `uvec2` `uvec3` `uvec4` `vec2` `vec3` `vec4` `mat2` `mat3` `mat4` | 构造或显式转换；严格按签名分解和组合。都是表达式类型，不因此取得任何场景数据。无 `double`/非方阵 `matMxN` 构造器。 |
| `radians` `degrees` `sin` `cos` `tan` `asin` `acos` `atan` `sinh` `cosh` `tanh` `asinh` `acosh` `atanh` | 角度、三角和双曲函数；浮点标量/向量。`atan` 有单参和双参；不是任意混合宽度。 |
| `pow` `exp` `log` `exp2` `log2` `sqrt` `inversesqrt` | 浮点标量/向量；原始数学定义域，不由宿主钳制非法值。 |
| `abs` `sign` `floor` `trunc` `round` `roundEven` `ceil` `fract` `mod` `modf` `min` `max` `clamp` `mix` `step` `smoothstep` `isnan` `isinf` | 通用数值/选择；并非每个重载支持整数、标量广播或布尔掩码。`modf` 第二实参须是可写同宽值。代表性 `modf` 在两个 GLSL 档通过。 |
| `floatBitsToInt` `floatBitsToUint` `intBitsToFloat` `uintBitsToFloat` | 位重解释，不是 `int(...)` 或 `float(...)` 数值转换。跟 `fma`、位域运算的版本门槛不同。 |
| `length` `distance` `dot` `cross` `normalize` `reflect` `refract` `faceforward` | 几何运算；`cross` 用 `vec3`，折射系数是标量。另有局部数组 `a.length()`，不是 uniform 数组支持；局部数组探针在两个 GLSL 档通过。 |
| `matrixCompMult` `outerProduct` `transpose` `determinant` `inverse` | 方阵；按分量乘法与线性代数乘法不同。`inverse` 不修复奇异矩阵。`determinant(mat2(...))` 动态探针通过两档。 |
| `lessThan` `greaterThan` `lessThanEqual` `greaterThanEqual` `equal` `notEqual` `any` `all` `not` | 逐分量比较/布尔向量规约。`equal`/`notEqual` 有布尔向量重载，大小比较没有。 |
| `fma` `frexp` `ldexp` | 不是场景数据缺口。动态调用通过 Vulkan GLSL 450，当前 GLSL 330 拒绝代表性调用。`frexp` 输出指数；固定上游还把 `ldexp` 的指数登记为 `out`，尽管 GLSL 把它当输入，所以 `ldexp(x, 2)` 在 Godot 前端即被拒绝，实测可写局部 `int` 能过前端，这不是 Domiro 规则。 |
| `packHalf2x16` `packUnorm2x16` `packSnorm2x16` `packUnorm4x8` `packSnorm4x8` `unpackHalf2x16` `unpackUnorm2x16` `unpackSnorm2x16` `unpackUnorm4x8` `unpackSnorm4x8` | `vec2/vec4` 和 `uint` 间打包解包，不是纹理采样。上游表**没**把这一组标为 `high_end`，但现有 330 包装没有启用所需扩展；实际抽查了 half、unorm 2×16 和 4×8。 |
| `bitfieldExtract` `bitfieldInsert` `bitfieldReverse` `bitCount` `findLSB` `findMSB` | 整数标量/向量与位域；不应借浮点替代。上游将某些无符号重载的返回类型列为 `uint`/`uvecN`（与 GLSL 的计数/索引签名不完全相同，不能仅凭 GLSL 过编译声称语义等价）。无符号组合和位域探针过 Vulkan GLSL 450，GLSL 330 在首个相关调用失败。 |
| `umulExtended` `imulExtended` `uaddCarry` `usubBorrow` | 精确整数高/低位、进位/借位，输出参数必须是可写 lvalue。Vulkan GLSL 450 过组合探针，GLSL 330 在 `umulExtended` 拒绝。 |

## 依赖纹理或片元邻域的语言函数

| 上游名称 | 当前条件及验证边界 |
| --- | --- |
| `texture` `textureProj` `textureLod` `texelFetch` `textureProjLod` `textureGrad` `textureProjGrad` `textureSize` | 使用真实绑定及其坐标维数、纹理格式、mip 链、采样器状态。空间 `fragment()` 的 `sampler2D` 八种调用在两个 GLSL 档通过。顶点阶段不能借 helper 绕过空间材质采样限制；`texelFetch` 读取整数像素位置，不走普通过滤/寻址。显式梯度和 LOD 不等同于隐式片元导数。 |
| `textureGather` | 依赖同一个纹理绑定，不需要新场景资源。使用第三通道参数时须是 `[0,3]` 内的整型常量；动态值和 `4` 都在 Godot 前端失败。`sampler2D` 有效调用通过 450，当前 330 拒绝。 |
| `textureQueryLod` | 返回 LOD 信息而非 mip 数；登记为仅片元函数。450 通过。glslang 的 330 验证会接受，RTX 4070 Ti WGL 却拒绝同档调用，报告需 GLSL 400 或扩展。封包现在提前拒绝 OpenGL 阶段中的该调用；使用真实绑定的 Vulkan 专用阶段不受此限制。 |
| `textureQueryLevels` | 查询绑定纹理的 mip 数，不要求着色器输入屏幕资源。`sampler2D` 代表调用通过 450、当前 330 拒绝。 |
| `dFdx` `dFdy` `fwidth` | 片元邻域内的普通导数，不是材质属性或模型空间梯度。两个 GLSL 档通过；顶点、粒子计算探针被前端拒绝。在非一致控制流或覆盖边界避免假设数值稳定，不能仅由编译证明 Y 方向/邻域跨后端像素相同。 |
| `dFdxCoarse` `dFdxFine` `dFdyCoarse` `dFdyFine` `fwidthCoarse` `fwidthFine` | 同样仅片元。450 通过组合探针，330 在 `dFdxFine` 失败；普通导数不能冒充 fine/coarse。 |

移植使用 `textureQueryLod` 的代码时，即使 `glslangValidator -S frag` 对 GLSL 330 返回成功，也不要据此判断 WGL 可用：RTX 4070 Ti 上的 WGL 3.3 实测要求 GLSL 400 或扩展（`C7532`）。需要保留精确查询时只能放到支持该查询和采样资源的 Vulkan 专用阶段；对于双后端材质，请重写效果而不是用推算值冒充查询结果。

纹理背后能否读到正确数据，比函数名能否解析更重要：

- **现有绑定**：`spatial` 材质最多 4 个本地、非数组 `sampler2D`（`fragment()`/`light()`）；`canvas_item` 有宿主自带 `TEXTURE`，不是任意材质贴图声明；`texture_blit` 有 `hint_blit_source0`…`hint_blit_source3` 指向已声明输入；`sky` 的 `RADIANCE` 走既有八面体映射和 pass 资源。`sky` 中 `texture(RADIANCE, dir)` 按 Godot 的特殊路径降为显式 LOD 采样，不应把所有 `samplerCube` 或所有查询视为等价。`particles`/`fog` 没有该通用材质 sampler 绑定。
- **没有通用绑定**：`isampler2D`、`usampler2D`、`[iu]sampler2DArray`/`sampler2DArray`、`[iu]sampler3D`/`sampler3D`、`samplerCube`、`samplerCubeArray`、`samplerExternalOES` 在上游语言中登记，不表示能作为 Domiro 作者纹理绑定。换成普通 `sampler2D` 会改变类型或维数，并不等价。
- **视口采样使用宿主快照**：`hint_screen_texture` 可用于空间材质和主视口 Canvas，时序各不相同；`hint_depth_texture` 和 `hint_normal_roughness_texture` 可用于受支持的空间片元。三种提示都不是从 `uniforms` 传入的路径，更不是系统桌面。见[取色](../project.md#读取本视口已经绘制的颜色)、[深度](../project.md#读取当前相机的不透明深度)、[法线与粗糙度](../project.md#读取当前相机的不透明法线与粗糙度)。

## 声明、属性及 hint 依赖

- **数值 ABI**：本地 `bool/int/uint/float`、各自 2/3/4 宽向量、方阵 `mat2/3/4` 可反射为命名 uniform；每程序最多 16 个 16 字节槽，矩阵每列一槽。布尔值是布尔，整数保留有符号/无符号 32 位，浮点/矩阵值使用有限 binary32，矩阵按列。仅实际读取的工程全局由 Run 级存储提供，同名同型，不接受 shader 默认值；实例按宿主准入，Godot 不接受实例矩阵。局部结构体/数组和成员访问不是对应的 uniform 传输能力；uniform 数组及作为动画值的 sampler 仍不支持。
- **纯数值声明提示**：`hint_range`/`hint_enum` 由上游校验，提供编辑提示，不会夹取数值或限制整数只能是标签序号。`source_color` 不同，会决定颜色值进入着色器的转换；`color_conversion_disabled` 保留原色值，不能把两者视为同义。`instance_index` 是 Godot 源声明的索引提示，Domiro 须区分“解析它”和“共享 Godot 引擎的索引布局”：现有程序按自己的反射槽绑定，不承诺 Godot 实例 UBO 地址。`no_storage`/`no_editor` 是 Godot 用途标志，不是 Domiro 保存/暴露 API；空间 sampler 还会拒绝非默认 property usage。
- **贴图状态与资源提示**：空间本地纹理可选 `source_color` 或 `hint_normal`（分别区分颜色和线性法线数据），以及 `filter_nearest`、`filter_linear`、`filter_nearest_mipmap`、`filter_linear_mipmap`、`repeat_enable`/`repeat_disable`。`*_mipmap_anisotropic`、`hint_roughness_normal`、`hint_roughness_r/g/b/a/gray`、`hint_default_black/white/transparent` 和 `hint_anisotropy` 不支持。`texture_blit` 使用自己的源槽提示与采样规则，不能照搬空间材质的声明。
