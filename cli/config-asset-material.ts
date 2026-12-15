import type { ConfigField } from './config-metadata';

const builtin = '仅适用于不引用 Godot shader 的内置材质。';
const mask = '仅 alphaMode 为 mask 时可用。';
const opaque = '要求 alphaMode 为 opaque（可省略）；不可与 shader 共用。';
const baseSampler = '必须同时声明 baseTexture；不可与 shader 共用。';
const materialUniform = '仅绑定 spatial shader 声明的材质参数，不能覆盖 instance 或 global uniform。局部纹理按声明绑定 TGA、相机画面、空间网页或按需加载的 TGA；当前视口输入由宿主提供。';
const noReflection = '目录查询不读取、编译或执行 shader，不枚举具体资源的声明。';
const readonlyShader = '这些选择器仅描述 Godot 源文件，不是 JSON 键，不可通过 config set/patch 写入。';
const localSampler = '仅 spatial 和 texture_blit 支持作者命名的局部 sampler2D；不支持数组、instance 或 global sampler。';
const required = { required: true } as const;
const closedObject = { additionalProperties: false } as const;
const relativePath = { projectRelative: true, nonBlank: true, noParentTraversal: true, resolvesWithinProject: true, regularFile: true } as const;
const shaderPath = { ...relativePath, extensions: ['.shader', '.gdshader'], caseSensitiveExtension: true } as const;
const rgba = { length: 4, components: { type: 'number', finite: true, minimum: 0, maximum: 1 } } as const;
const rgb = { ...rgba, length: 3 } as const;
const colorComponent = rgba.components;
const shaderName = '^[A-Za-z_][A-Za-z0-9_]{0,63}$';
const nodeId = '^[A-Za-z_][A-Za-z0-9_-]{0,63}$';
const wrap = ['repeat', 'mirroredRepeat', 'clampToEdge'] as const;
const mag = ['nearest', 'linear'] as const;
const min = [...mag, 'nearestMipmapNearest', 'linearMipmapNearest', 'nearestMipmapLinear', 'linearMipmapLinear'] as const;
const textureFile = { ...relativePath, format: 'TGA', conventionalExtension: '.tga' } as const;
const finiteFloat32 = { finite: true, binary32: true } as const;
const uniformTypes = ['float','vec2','vec3','vec4','bool','bvec2','bvec3','bvec4','int','ivec2','ivec3','ivec4','uint','uvec2','uvec3','uvec4','mat2','mat3','mat4'] as const;
const int32 = { type: 'number', integer: true, minimum: -2147483648, maximum: 2147483647 } as const;
const uint32 = { type: 'number', integer: true, minimum: 0, maximum: 4294967295 } as const;
const uniformValue = [
  { type: 'number', declaration: 'float', ...finiteFloat32 },
  { type: 'array', declaration: 'vec2', length: 2, components: { type: 'number', ...finiteFloat32 } },
  { type: 'array', declaration: 'vec3', length: 3, components: { type: 'number', ...finiteFloat32 } },
  { type: 'array', declaration: 'vec4', length: 4, components: { type: 'number', ...finiteFloat32 } },
  { type: 'boolean', declaration: 'bool' },
  { ...int32, declaration: 'int' },
  { ...uint32, declaration: 'uint' },
  ...([2,3,4] as const).flatMap(length => [
    { type: 'array', declaration: `bvec${length}`, length, components: {type:'boolean'} } as const,
    { type: 'array', declaration: `ivec${length}`, length, components: int32 } as const,
    { type: 'array', declaration: `uvec${length}`, length, components: uint32 } as const,
    { type: 'array', declaration: `mat${length}`, length:length*length, order:'column-major',
      components: {type:'number', ...finiteFloat32} } as const,
  ]),
] as const;
const uniformOverrideValue = uniformValue.map(value => value.declaration==='float'
  ? { ...value, noUnderflowToZero: true }
  : value.type==='array' && value.components.type==='number' && 'binary32' in value.components
    ? { ...value, components: { ...value.components, noUnderflowToZero: true } } : value);
const fragmentOps = ['baseColor', 'directLight', 'bakedLight', 'normal', 'constant', 'add', 'mul', 'mix', 'clamp'] as const;
const earlierNode = { ...required, references: 'earlier-node-id' } as const;
const shaderTypes = ['spatial', 'canvas_item', 'particles', 'sky', 'fog', 'texture_blit'] as const;
const shaderHosts = {
  spatial: 'material.shader',
  canvas_item: 'canvasItems[].shader / ui.panels[].canvasShaders.*.shader',
  particles: 'scene.particles[].shader',
  sky: 'scene.environment.sky.shader',
  fog: 'scene.fogVolumes[].shader',
  texture_blit: 'textureBlits[].shader',
} as const;
const stages = {
  spatial: ['vertex', 'fragment', 'light'],
  canvas_item: ['vertex', 'fragment', 'light'],
  particles: ['start', 'process'],
  sky: ['sky'],
  fog: ['fog'],
  texture_blit: ['blit'],
} as const;
const renderModes = {
  spatial: ['unshaded', 'ambient_light_disabled', 'diffuse_lambert', 'diffuse_burley', 'diffuse_lambert_wrap', 'diffuse_toon',
    'specular_schlick_ggx', 'specular_disabled', 'specular_toon', 'cull_back', 'cull_front', 'cull_disabled',
    'blend_mix', 'blend_add', 'blend_sub', 'blend_mul', 'blend_premul_alpha', 'alpha_to_coverage', 'alpha_to_coverage_and_one',
    'depth_draw_opaque', 'depth_test_default', 'depth_test_disabled', 'depth_test_inverted', 'depth_prepass_alpha',
    'wireframe', 'shadow_to_opacity', 'specular_occlusion_disabled', 'fog_disabled', 'vertex_lighting', 'sss_mode_skin', 'particle_trails'],
  canvas_item: ['unshaded', 'light_only', 'blend_mix', 'blend_add', 'blend_sub', 'blend_mul', 'blend_premul_alpha',
    'blend_disabled', 'skip_vertex_transform', 'world_vertex_coords'],
  particles: ['disable_velocity', 'disable_force', 'collision_use_scale', 'keep_data'],
  sky: ['use_half_res_pass', 'use_quarter_res_pass', 'use_debanding', 'disable_fog'],
  fog: [],
  texture_blit: ['blend_disabled', 'blend_mix', 'blend_add', 'blend_sub', 'blend_mul', 'blend_premul_alpha'],
} as const;

// Static discovery only. Author entries describe the sidecar grammar; they do not add project-file write routes.
export const materialConfigFields: Record<string, ConfigField> = {
  material: { type: 'object', description: '独立的材质 JSON 资产，不是工程根键。',
    constraints: { ...closedObject, conventionalExtension: '.material.json' },
    conditions: ['网格面以工程相对路径引用材质；验证 format 而非文件后缀。内置材质字段与自定义 shader 互斥。'] },
  'material.path': { type: 'string', access: 'readonly', description: '网格面引用的材质文件路径（不是材质 JSON 字段）。',
    constraints: { ...relativePath, conventionalExtension: '.material.json' } },
  'material.format': { type: 'string', description: '材质资产格式标识。', allowed: ['domiro.material/1'], constraints: required },
  'material.shadowOnly': { type: 'boolean', description: '只显示真实动态投影的黑色透明合成平面。', default: false,
    conditions: ['Vulkan；true 不可与其他材质选项混用。实例使用 receiveShadow=true 且不投影。'] },
  'material.stencilBits': { type: 'boolean', description: '把模板引用值作为位掩码，供多个遮罩求交集；只在通过遮罩测试的区域绘制和拾取目标，不改变碰撞，也不能借此隔墙点选。',
    conditions: ['仅用于声明了 stencil_mode 的空间着色器；写入者各占一位，读取者可要求多位同时匹配。省略时仍按原有模板引用比较。'] },
  'material.baseColorFactor': { type: 'array', description: '线性 RGBA 基色乘数。', default: [1, 1, 1, 1], constraints: rgba, conditions: [builtin] },
  'material.baseColorFactor[]': { type: 'number', description: '基色乘数的单个线性 RGBA 分量。', constraints: colorComponent, conditions: [builtin] },
  'material.vertexColorAsAlbedo': { type: 'boolean', description: '用插值后的线性顶点 RGBA 乘以基色。网格未提供顶点颜色时使用白色。', default: false, conditions: [builtin] },
  'material.alphaMode': { type: 'string', description: '不透明、混合或裁切模式。', default: 'opaque', allowed: ['opaque', 'blend', 'mask'], conditions: [builtin] },
  'material.alphaCutoff': { type: 'number', description: '裁切透明度阈值。', default: 0.5,
    constraints: { minimum: 0, finite: true, binary32: true }, conditions: [builtin, mask, '验证器未将上限限定为 1。'] },
  'material.baseTexture': { type: 'string', description: '以网格 UV 采样的工程相对基色 TGA。', constraints: textureFile, conditions: [builtin] },
  'material.baseTextureResidency': { type: 'string', description: '选择按视图需求逐步上传、缩减或释放实际 mip 图像存储。省略则一次完整装载。', allowed: ['camera'],
    constraints: { baseTextureMaximumExtent: 2048, maximumDistinctSceneTextures: 32 }, conditions: [builtin, '仅 opaque 三角形材质的静态 baseTexture；不适用于粒子绘制材质。'] },
  'material.baseSampler': { type: 'object', description: '基色纹理的逐材质采样状态。', constraints: closedObject, conditions: [baseSampler] },
  'material.baseSampler.wrapS': { type: 'string', description: '纹理 S 轴（U）寻址模式。', allowed: wrap, constraints: required, conditions: [baseSampler] },
  'material.baseSampler.wrapT': { type: 'string', description: '纹理 T 轴（V）寻址模式。', allowed: wrap, constraints: required, conditions: [baseSampler] },
  'material.baseSampler.minFilter': { type: 'string', description: '缩小过滤，可指定 mipmap 采样方式。', allowed: min, constraints: required, conditions: [baseSampler] },
  'material.baseSampler.magFilter': { type: 'string', description: '放大过滤。', allowed: mag, constraints: required, conditions: [baseSampler] },
  'material.lightmap': { type: 'string', description: '以 UV2 采样的工程相对烘焙光照 TGA。',
    constraints: textureFile, conditions: [builtin, '引用此材质的面须在每个角点声明 uv2。'] },
  'material.transmittance': { type: 'object', description: '使用灯光阴影深度差的薄层背光透射。', constraints: closedObject, conditions: [opaque] },
  'material.transmittance.color': { type: 'array', description: '线性透射 RGB。', constraints: {...rgb,...required}, conditions: [opaque] },
  'material.transmittance.depth': { type: 'number', description: '世界单位中的正吸收距离。', constraints: {...finiteFloat32,...required,exclusiveMinimum:0}, conditions: [opaque] },
  'material.transmittance.amount': { type: 'number', description: '透射权重。', default:1, constraints:colorComponent, conditions:[opaque] },
  'material.transmittance.boost': { type: 'number', description: '透射角度项的加量。', default:0, constraints:colorComponent, conditions:[opaque] },
  'material.toonRamp': { type: 'array', description: '按光照阈值排序的卡通色带。', constraints: { minItems: 1, maxItems: 8 }, conditions: [builtin] },
  'material.toonRamp[]': { type: 'object', description: '一个卡通光照色带。', constraints: closedObject, conditions: [builtin] },
  'material.toonRamp[].threshold': { type: 'number', description: '该色带的起始阈值。',
    constraints: { ...required, finite: true, minimum: -1, maximum: 1, firstValue: -1, strictlyIncreasingAfterBinary32Rounding: true }, conditions: [builtin] },
  'material.toonRamp[].color': { type: 'array', description: '色带的线性 RGB。', constraints: { ...rgb, ...required }, conditions: [builtin] },
  'material.toonRamp[].color[]': { type: 'number', description: '色带颜色的单个 RGB 分量。', constraints: colorComponent, conditions: [builtin] },
  'material.fragment': { type: 'object', description: '内置材质的声明式 RGB 片元图。', constraints: closedObject, conditions: [builtin] },
  'material.fragment.nodes': { type: 'array', description: '按依赖顺序排列的片元节点。',
    constraints: { ...required, minItems: 1, maxItems: 16, uniqueBy: 'id' }, conditions: [builtin, '操作数只能引用更早的节点。'] },
  'material.fragment.nodes[]': { type: 'object', description: '一个片元节点；只接受所选操作的参数。', constraints: closedObject, conditions: [builtin] },
  'material.fragment.nodes[].id': { type: 'string', description: '图内唯一的节点 ID。', constraints: { ...required, pattern: nodeId }, conditions: [builtin] },
  'material.fragment.nodes[].op': { type: 'string', description: '节点的读取、常量或运算类型。', allowed: fragmentOps, constraints: required, conditions: [builtin] },
  'material.fragment.nodes[].value': { type: 'array', description: '常量节点的 RGB 值。', constraints: { ...rgb, requiredFor: ['constant'] },
    conditions: [builtin, '仅 op 为 constant 时可用，且必填。'] },
  'material.fragment.nodes[].value[]': { type: 'number', description: '常量节点的单个 RGB 分量。', constraints: colorComponent, conditions: [builtin, '仅 op 为 constant 时可用。'] },
  'material.fragment.nodes[].a': { type: 'string', description: '第一个输入，引用更早的节点 ID。',
    constraints: { references: earlierNode.references, requiredFor: ['add', 'mul', 'mix', 'clamp'] }, conditions: [builtin, '仅 add、mul、mix、clamp 可用，且必填。'] },
  'material.fragment.nodes[].b': { type: 'string', description: '第二个输入，引用更早的节点 ID。',
    constraints: { references: earlierNode.references, requiredFor: ['add', 'mul', 'mix'] }, conditions: [builtin, '仅 add、mul、mix 可用，且必填。'] },
  'material.fragment.nodes[].t': { type: 'string', description: '混合权重的输入，引用更早的节点 ID。',
    constraints: earlierNode, conditions: [builtin, '仅 op 为 mix 时可用，且必填。'] },
  'material.fragment.output': { type: 'string', description: '作为图输出的现有节点 ID。', constraints: { ...required, references: 'node-id' }, conditions: [builtin] },
  'material.toonOutline': { type: 'object', description: '不透明材质的卡通外轮廓。',
    constraints: closedObject, conditions: [opaque, '打包运行要求 Player 支持 materialOutline。'] },
  'material.toonOutline.thickness': { type: 'number', description: '外轮廓厚度。', unit: 'world-unit', exclusiveMinimum: 0,
    constraints: { ...required, maximum: 1, binary32: true, noUnderflowToZero: true }, conditions: [opaque] },
  'material.toonOutline.color': { type: 'array', description: '外轮廓的线性 RGB。', constraints: { ...rgb, ...required }, conditions: [opaque] },
  'material.toonOutline.color[]': { type: 'number', description: '外轮廓颜色的单个 RGB 分量。', constraints: colorComponent, conditions: [opaque] },
  'material.toonInteriorInk': { type: 'object', description: '不透明材质的内部轮廓线。', constraints: closedObject,
    conditions: [opaque, '须至少设定 creaseDegrees 或启用 materialBoundary；打包运行要求 Player 支持 materialInteriorInk。'] },
  'material.toonInteriorInk.widthPx': { type: 'number', description: '内部线宽。', unit: 'px',
    constraints: { ...required, minimum: 0.5, maximum: 16 }, conditions: [opaque] },
  'material.toonInteriorInk.color': { type: 'array', description: '内部线的线性 RGB。', constraints: { ...rgb, ...required }, conditions: [opaque] },
  'material.toonInteriorInk.color[]': { type: 'number', description: '内部线颜色的单个 RGB 分量。', constraints: colorComponent, conditions: [opaque] },
  'material.toonInteriorInk.creaseDegrees': { type: 'number', description: '绘制折痕的夹角阈值；省略则关闭折痕线。', unit: 'degree',
    constraints: { minimum: 1, maximum: 179 }, conditions: [opaque, '未启用 materialBoundary 时必填。'] },
  'material.toonInteriorInk.materialBoundary': { type: 'boolean', description: '是否为不同材质的接边绘制内线。', default: false,
    conditions: [opaque, '省略 creaseDegrees 时必须为 true。'] },
  'material.shader': { type: 'string', description: '独立 Godot spatial shader 的工程相对文件路径。',
    constraints: { ...shaderPath, shaderType: 'spatial' },
    conditions: ['不可与内置材质字段共用；可同时设置 uniforms。实际打包仍须通过 shader 编译和 Player 能力检查。', noReflection] },
  'material.uniforms': { type: 'object', description: '材质资源上共享的 shader uniform 覆写。',
    constraints: { maxNumericSlots: 16, slotsPerMatrix:'columns', maxSamplers: 4, keyPattern: shaderName }, conditions: [materialUniform, noReflection] },
  'material.uniforms.*': { type: 'json', description: '按声明名称提供数值或纹理绑定。',
    constraints: { keyPattern: shaderName, oneOf: [...uniformOverrideValue, { type: 'string', declaration: 'sampler2D', ...textureFile },
      {type:'object', required:['cameraTexture'], additionalProperties:false},
      {type:'object', required:['webSurface'], additionalProperties:false},
      {type:'object', required:['texture','residency'], additionalProperties:false}] }, conditions: [
      materialUniform, '向量写等宽数组；mat2/3/4 按列平铺为 4/9/16 项。纹理绑定不可动画。', noReflection] },
  'material.uniforms.*.cameraTexture': { type: 'string', description: '读取指定的另一个镜头，不是系统桌面或当前镜头的隐式纹理。', conditions: ['引用 cameraTextures[].id；要求 source_color 采样器。'] },
  'material.uniforms.*.webSurface': { type: 'string', description: '采样 spatial:true 的本地网页纹理。', platforms:['win32','linux'],
    constraints:{ref:'webSurfaces[].id'}, conditions:['仅限 source_color、repeat_disable 的 sampler2D，使用 filter_linear 或 filter_nearest。'] },
  'material.uniforms.*.texture': { type: 'string', description: '参与 shader 清晰度反馈的不可变 TGA 路径。', constraints: {...textureFile, maximumExtent: 2048},
    conditions: ['同时设置 residency；只对使用 STREAMING_LOD 的不透明 spatial 片元和 source_color 采样器开放。'] },
  'material.uniforms.*.residency': { type: 'string', description: '在相机按需加载策略上接收 shader 的纹理层级请求，不保证请求当帧已加载。',
    allowed: ['camera'], conditions: ['须配合 texture，不可与 cameraTexture 混用。每个场景至多 32 个按需加载的纹理槽。'] },

  texture: { type: 'object', access: 'readonly', description: '纹理文件约束；不是作者 JSON 对象或工程根键。',
    constraints: { format: 'TGA' }, conditions: ['材质纹理采样状态属于 material.baseSampler，不写入纹理资产。'] },
  'texture.path': { type: 'string', access: 'readonly', description: '纹理的工程相对文件路径。', constraints: textureFile,
    conditions: ['材质按内容验证 TGA；textureBlits 的作者引用明确要求 .tga 后缀。'] },
  'texture.format': { type: 'string', access: 'readonly', description: '渲染场景打包支持的纹理编码。', allowed: ['TGA'],
    constraints: { imageType: [2, 10], colorMap: false, origin: 'top-left', bitsPerPixel: [24, 32] },
    conditions: ['2 为原始像素，10 为无损 RLE；每包至多 128 个像素且不可跨行。'] },
  'texture.width': { type: 'number', access: 'readonly', description: 'TGA 头部声明的纹理宽度。', unit: 'px', constraints: { integer: true, minimum: 1, maximum: 8192 } },
  'texture.height': { type: 'number', access: 'readonly', description: 'TGA 头部声明的纹理高度。', unit: 'px', constraints: { integer: true, minimum: 1, maximum: 8192 } },

  shader: { type: 'object', access: 'readonly', description: '独立 Godot shader 文本的声明目录，不是工程根键。',
    conditions: [readonlyShader, noReflection, '支持范围按宿主和渲染阶段区分；见 docs/project.md 中的后端对照。'] },
  'shader.path': { type: 'string', access: 'readonly', description: 'Godot shader 源文件路径的约束。', constraints: shaderPath,
    conditions: ['要改材质的引用路径，编辑材质 JSON 的 shader 字段。'] },
  'shader.source': { type: 'string', access: 'readonly', description: 'Godot 源文本约束（不返回文件内容）。',
    constraints: { encoding: 'UTF-8', maxBytes: 256 * 1024, allowNul: false, regularFile: true }, conditions: [readonlyShader, noReflection] },
  'shader.shader_type': { type: 'string', access: 'readonly', description: 'Godot 源文本中的 shader_type 声明。', allowed: shaderTypes,
    constraints: { ...required, hosts: shaderHosts }, conditions: [readonlyShader, '类型必须匹配引用方；材质文件只接受 spatial。'] },
  'shader.stages': { type: 'array', access: 'readonly', description: '各宿主接受的 Godot 入口函数。', constraints: { byShaderType: stages } },
  'shader.stages[]': { type: 'string', access: 'readonly', description: '一个 Godot shader 入口函数名。',
    allowed: [...new Set(Object.values(stages).flat())], constraints: { byShaderType: stages },
    conditions: ['spatial 须有 fragment()，可选 vertex()；仅光照材质可有 light()。',
      'particles 至少声明 start() 或 process()；sky、fog、texture_blit 分别须有 sky()、fog()、blit()。',
      'spatial 的不透明 vertex() 支持方向阴影；显式写入裁剪坐标 POSITION 时不可与方向阴影共用。'] },
  'shader.render_mode': { type: 'array', access: 'readonly', description: 'Godot render_mode 声明的模式词。', constraints: { byShaderType: renderModes } },
  'shader.render_mode[]': { type: 'string', access: 'readonly', description: '一个 Godot 渲染模式词。',
    allowed: [...new Set(Object.values(renderModes).flat())], constraints: { byShaderType: renderModes },
    conditions: ['这些模式不能任意组合。spatial 默认逐像素受光；vertex_lighting 改为按顶点求光。alpha_to_coverage 在多重采样下才有平滑裁剪边缘的效果。',
      'fog_disabled 只让当前材质忽略雾；sss_mode_skin 用于皮肤漫反射；particle_trails 使用已启用的粒子历史带面。',
      'fog 不接受 render_mode；texture_blit 最多一个混合模式，省略时为 blend_disabled。'] },
  'shader.uniforms': { type: 'object', access: 'readonly', description: '按作者名称索引的数值 uniform 声明目录。',
    constraints: { maxSlots: 16, slotsPerMatrix:'columns', keyPattern: shaderName, types: uniformTypes, arrayUniforms: false }, conditions: [noReflection] },
  'shader.uniforms.*': { type: 'object', access: 'readonly', description: '一个作者命名的非数组数值 uniform 声明。',
    constraints: { keyPattern: shaderName, types: uniformTypes }, conditions: [noReflection] },
  'shader.uniforms.*.type': { type: 'string', access: 'readonly', description: '数值 uniform 的 Godot 类型。', allowed: uniformTypes },
  'shader.uniforms.*.scope': { type: 'string', access: 'readonly', description: '数值 uniform 的反射作用域。', allowed: ['material', 'instance', 'global'],
    conditions: ['普通 uniform 对应 material；instance 不适用于矩阵、sky、fog 或 texture_blit。global uniform 须与工程 shaderGlobals 同名同类型。'] },
  'shader.uniforms.*.hint': { type: 'string', access: 'readonly', description: '可选数值 uniform 提示词。', allowed: ['hint_range'],
    conditions: ['可不填写提示；编译器仍验证提示与类型是否匹配。'] },
  'shader.uniforms.*.default': { type: 'number', access: 'readonly', description: '源声明可提供的数值 uniform 初值。',
    constraints: { oneOf: uniformValue }, conditions: ['global uniform 禁止在 shader 内指定初值；初值从工程 shaderGlobals 取得。', noReflection] },
  'shader.samplers': { type: 'object', access: 'readonly', description: '按作者名称索引的宿主采样器声明目录。',
    constraints: { maxPropertiesByShaderType: { spatial: 4, texture_blit: 16 }, keyPattern: shaderName }, conditions: [localSampler, noReflection] },
  'shader.samplers.*': { type: 'object', access: 'readonly', description: '按名绑定的材质纹理或 blit 源采样器。',
    constraints: { keyPattern: shaderName, shaderTypes: ['spatial', 'texture_blit'], scope: 'material', arrayUniforms: false },
    conditions: [localSampler, 'spatial 在 fragment/light 中采样；blit 在 blit() 中采样，同一源槽的别名必须采用相同过滤与重复设置。', noReflection] },
  'shader.samplers.*.type': { type: 'string', access: 'readonly', description: '采样器的 Godot 类型。', allowed: ['sampler2D'], conditions: [localSampler] },
  'shader.samplers.*.hint': { type: 'string', access: 'readonly', description: 'source_color 对 RGB 解码；hint_screen_texture、hint_depth_texture、hint_normal_roughness_texture 隐式读取自有视口，不能绑定文件。深度和法线/粗糙度仅最近点、边缘钳制。blit 必须指定源槽。',
    constraints: { byShaderType: { spatial: ['source_color', 'hint_normal', 'hint_screen_texture', 'hint_depth_texture', 'hint_normal_roughness_texture'], texture_blit: ['hint_blit_source0', 'hint_blit_source1', 'hint_blit_source2', 'hint_blit_source3'] } }, conditions: [localSampler] },
  'shader.samplers.*.filter': { type: 'string', access: 'readonly', description: 'Godot sampler 过滤提示，不支持各向异性。',
    allowed: ['filter_nearest', 'filter_linear', 'filter_nearest_mipmap', 'filter_linear_mipmap'], conditions: [localSampler] },
  'shader.samplers.*.repeat': { type: 'string', access: 'readonly', description: 'Godot sampler 重复寻址提示。',
    allowed: ['repeat_enable', 'repeat_disable'], conditions: [localSampler] },
};

export const materialConfigSources: Record<string, readonly string[]> = {
  material: ['cli/assets.ts', 'cli/render-materials.ts', 'cli/render-scene.ts', 'cli/render-shader.ts', 'cli/app-pack.ts'],
  texture: ['cli/assets.ts', 'cli/render-scene.ts', 'cli/render-blit.ts'],
  shader: ['cli/assets.ts', 'cli/app-pack.ts', 'cli/render-shader.ts', 'cli/shader-host-properties.ts',
    'cli/canvas-mounts.ts', 'cli/render-canvas-shader.ts', 'cli/render-particles.ts', 'cli/sky-shader.ts', 'cli/fog-shader.ts', 'cli/render-blit.ts',
    'tooling/godot-shader/adapter.cpp', 'tooling/godot-shader/host_mode.hpp', 'tooling/godot-shader/host_spatial.hpp', 'tooling/godot-shader/host_canvas.hpp',
    'tooling/godot-shader/host_particles.hpp', 'tooling/godot-shader/host_sky.hpp', 'tooling/godot-shader/host_fog.hpp', 'tooling/godot-shader/host_blit.hpp'],
};
