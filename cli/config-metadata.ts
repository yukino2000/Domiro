import { localBehaviorEventTypes, projectConfigFields, projectConfigSources } from './config-project-schema';
import { geometryConfigFields, geometryConfigSources } from './config-asset-geometry';
import { materialConfigFields, materialConfigSources } from './config-asset-material';
import { panelConfigFields, panelConfigSources } from './config-asset-panel';

type Platform = 'win32' | 'linux';
type JsonType = 'string' | 'number' | 'boolean' | 'array' | 'object' | 'json';
type Scalar = string | number | boolean;

export type ConfigField = Readonly<{
  type: JsonType;
  description: string;
  access?: 'author' | 'readonly' | 'unsupported';
  default?: Scalar | readonly number[];
  allowed?: readonly Scalar[];
  exclusiveMinimum?: number;
  exclusiveMaximum?: number;
  unit?: string;
  apply?: 'reload-scene' | 'rebuild';
  platforms?: readonly Platform[];
  constraints?: Readonly<Record<string, unknown>>;
  conditions?: readonly string[];
  unsupportedValues?: readonly string[];
}>;

export const projections = ['orthographic', 'perspective'] as const;
export const shadingStyles = ['toon'] as const;
export const msaaValues = [1, 2, 4, 8] as const;
export const textureFilterValues = ['nearest', 'linear', 'linear-mipmap'] as const;
export const targetFpsValues = [30, 60, 120] as const;
export const viewTransformValues = ['standard', 'agx'] as const;
export const panelTransformModes = ['live', 'snapshot'] as const;
export const panelTransformLimits = Object.freeze({ positionDip: 16384, scale: 8, rotationDegrees: 360000 });
export const cameraDefaults = { orthoHeight: 2, fovYDegrees: 60, near: 0.1, far: 1000 } as const;
export { localBehaviorEventTypes };
export const fovLimit = 180;
export const surfaceFixedDip = { minimum: 16, maximum: 2048 } as const;
export const profileBuildFields = ['rendering'] as const;
export const removedPanelOps = ['panel.toss', 'panel.flight', 'flyPanel'] as const;

export const defaultRenderQuality = Object.freeze({
  msaa: 1, textureFilter: 'nearest', targetFps: 60,
  temporalAA: false, directionalShadows: false, viewTransform: 'standard',
} as const);

const gpuConditions = ['非默认 GPU 效果须匹配 Player、渲染后端及设备能力；查询不探测设备。'];
export const renderingSettings = {
  style: { type: 'string', default: shadingStyles[0], description: '项目默认材质风格', apply: 'rebuild', allowed: shadingStyles },
  msaa: { type: 'number', default: defaultRenderQuality.msaa, description: 'GPU 多重采样（1 为关闭）', apply: 'rebuild', allowed: msaaValues, unit: 'samples-per-pixel', conditions: gpuConditions },
  textureFilter: { type: 'string', default: defaultRenderQuality.textureFilter, description: 'GPU 场景纹理过滤', apply: 'rebuild', allowed: textureFilterValues, conditions: gpuConditions },
  targetFps: { type: 'number', default: defaultRenderQuality.targetFps, description: '桌面窗口目标帧率，不代表实际帧率', apply: 'rebuild', allowed: targetFpsValues, unit: 'frames/s', conditions: ['显式设置要求 Player 支持 qualityEffects。'] },
  temporalAA: { type: 'boolean', default: defaultRenderQuality.temporalAA, description: '时域覆盖抗锯齿', apply: 'rebuild', allowed: [false, true], conditions: gpuConditions },
  directionalShadows: { type: 'boolean', default: defaultRenderQuality.directionalShadows, description: '方向光投影', apply: 'rebuild', allowed: [false, true], conditions: gpuConditions },
  viewTransform: { type: 'string', default: defaultRenderQuality.viewTransform, description: 'GPU 颜色视图变换', apply: 'rebuild', allowed: viewTransformValues, conditions: gpuConditions },
} as const satisfies Record<string, ConfigField>;

const legacyCamera = '传统 camera 不能与 cameras 或 viewports 共存。未声明相机时，实际渲染也可能自动取景。';
const orthographic = '只适用正交投影；传统配置不可同时声明 verticalSize 和 orthoHeight。';
const perspective = '只适用透视投影。';
const panelRoot = 'Windows popup/透明 overlay 可使用完整面板变换；普通不透明主表面内嵌（Windows/GTK）只支持 live 相对位移。';
const propertyPosition = { minimum: -panelTransformLimits.positionDip, maximum: panelTransformLimits.positionDip };
const propertyScale = { exclusiveMinimum: 0, maximum: panelTransformLimits.scale };
const propertyRotation = { minimum: -panelTransformLimits.rotationDegrees, maximum: panelTransformLimits.rotationDegrees };
const desktop = ['win32', 'linux'] as const;
const windows = ['win32'] as const;
const legacyHeight = { type: 'number', description: '正交镜头可见高度', default: cameraDefaults.orthoHeight,
  apply: 'reload-scene', exclusiveMinimum: 0, unit: 'world-unit', conditions: [legacyCamera, orthographic] } as const;


// Also the packer's author root allowlist; nested descriptors live in the
// catalog without replacing compiler and native semantic validation.
export const projectRootFields = {
  format: { type: 'string', description: '作者项目格式标识（不是成品 manifest 格式）', allowed: ['domiro.project/1'], constraints: { required: true } },
  application: { type: 'object', description: '应用标识与入口场景', constraints: { required: true } },
  actions: { type: 'object', description: '动作定义源文件' },
  mcp: { type: 'object', description: '公开动作及其输入 schema' },
  camera: { type: 'object', description: '传统单镜头', conditions: [legacyCamera] },
  cameras: { type: 'array', description: '命名相机列表' },
  viewports: { type: 'array', description: '每个表面视口的活动相机' },
  rendering: { type: 'object', description: '项目渲染设置' },
  environment: { type: 'object', description: '项目环境光覆写；逐字段继承全局配置。', apply: 'rebuild' },
  events: { type: 'object', description: '显式业务事件、发布者和读取范围' },
  messages: { type: 'object', description: '外部双向会话可提交的显式应用消息' },
  display: { type: 'object', description: '呈现表面与视口' },
  audio: {type:'array',description:'按动作播放的音轨；非空间音乐或由主视口相机监听的三维单声道声源。',
    platforms:['win32'],constraints:{minItems:1,maxItems:16,uniqueBy:'id'}},
  inputComponents: { type:'array', description:'桌面表面的输入命中组件，重叠时最后声明的命中项优先',
    platforms:desktop, constraints:{minItems:1,maxItems:64,uniqueBy:'id'} },
  presentation: { type: 'object', description: '动作标记上的呈现绑定' },
  deformation: { type: 'array', description: '场景实例的 rig、skin 与片段声明' },
  ui: { type: 'object', description: '面板实例及指向面板 JSON 的引用' },
  canvasItems: { type: 'array', description: '主视口中的 Vulkan 或 WGL/OpenGL CanvasItem 着色四边形', constraints: { minItems: 1, maxItems: 64 } },
  webSurfaces: { type: 'array', description: '打包本地网页并绑定到主视口 CanvasItem 或空间材质，要求启用网页功能的桌面 Player',
    platforms: desktop, constraints: { minItems: 1, maxItems: 8, uniqueBy: 'id' } },
  canvasLights: { type: 'array', description: '主视口的定向或带纹理的点光源；只照亮 CanvasItem 四边形', constraints: { minItems: 1, maxItems: 8 } },
  canvasOccluders: { type: 'array', description: '主视口显式绘制的二维遮挡轮廓', constraints: { minItems: 1, maxItems: 8 } },
  canvasProjection: { type: 'object', description: '主视口 Canvas 2D 投影原点和缩放' },
  cameraTextures: { type: 'array', description: '在空间材质中采样项目命名相机的离屏画面，不包含桌面或界面',
    apply: 'rebuild', constraints: { minItems: 1, maxItems: 4 } },
  textureBlits: { type: 'array', description: '按声明顺序更新可绘制纹理的 Vulkan Godot texture_blit 通道', apply: 'rebuild',
    constraints: { minItems: 1, maxItems: 32 } },
  textureBlitFormats: { type: 'array', description: '按 TGA 资源声明 Vulkan 可绘制纹理的格式与可选初值', apply: 'rebuild',
    constraints: { minItems: 1, maxItems: 64 } },
  behaviors: { type: 'object', description: 'JS/TS 行为声明，按模块配置运行时能力' },
  jointChains: { type: 'array', description: '被动关节链，不隐含抓握或输入能力', constraints: { minItems: 1, maxItems: 64 } },
  interaction: { type: 'object', description: '抓取与交互刚体声明' },
  materialUniformOverrides: { type: 'array', description: '单个实例的材质 uniform 覆写，与共享资源值分离', constraints: { minItems: 1, maxItems: 4096 } },
  shaderGlobals: { type: 'object', description: '按 Godot global uniform 声明的名称定义工程初值；每个 Run 独立', apply: 'rebuild',
    constraints: { minProperties: 1, maxProperties: 128, types: ['float','vec2','vec3','vec4','bool','bvec2','bvec3','bvec4','int','ivec2','ivec3','ivec4','uint','uvec2','uvec3','uvec4','mat2','mat3','mat4'] } },
  nativeFrame: { type: 'object', description: '由 Domiro 私有 C/C++ 工具链构建的原生帧模块声明' },
  attachments: { type: 'array', description: '网格与骨骼之间的刚性挂接' },
  propertyClips: { type: 'array', description: '带显式关键帧的通用属性片段' },
  profiles: { type: 'object', description: '按名选择的工程覆写', constraints: { buildOverrideGroups: profileBuildFields }, conditions: ['只有显式选择的 profile 生效；不允许覆写项目身份。'] },
} as const satisfies Record<string, ConfigField>;
// Curated discovery catalog, not a second asset/runtime validator. Only put a literal
// default here when its meaning and applicability are known. Arrays use [] templates.
export const configFields: ReadonlyMap<string, ConfigField> = new Map<string, ConfigField>([
  ...Object.entries(projectRootFields),
  ['application.id', { type: 'string', description: '作者应用标识', constraints: { required: true, nonBlank: true, maxUtf8BytesAtPack: 256 } }],
  ['application.entryScene', { type: 'string', description: '工程相对的入口场景文件', apply: 'rebuild', constraints: { format: 'domiro.scene/1', requiredAtPack: true } }],
  ...Object.entries(renderingSettings).map(([name, field]): [string, ConfigField] => [`rendering.${name}`, field]),
  ['actions.sources', { type: 'array', description: '工程内的 domiro.action/1 文件路径', conditions: ['登记的动作并不自动公开；mcp.tools 选择工具。'] }],
  ['mcp.tools', { type: 'array', description: '可公开调用的工具声明', constraints: { maxItems: 64 } }],
  ['events.public[].publisher.program', { type: 'string', description: '公开业务事件的精确程序 ID', constraints: { maxUtf8Bytes: 128 }, conditions: ['省略 runtime 时引用已声明的 JS/TS 程序或模型行为；runtime:native 精确引用 nativeFrame 模块的 program 或 model。由程序提供匹配 payloadSchema 的对象，不得声明静态 payload。'] }],
  ['behaviors.modules[].capabilities.localEvents', { type: 'array', description: '按面板与节点显式授予程序的本地 UI 事件', constraints: { maxItems: 16 }, conditions: ['每项指定 panel/node/type；不是外部事件流。'] }],
  ['behaviors.modules[].capabilities.localEvents[].type', { type: 'string', description: '本地 UI 事件类型', allowed: localBehaviorEventTypes, conditions: ['目标类型必须匹配；pointer 仅 Windows 且节点须显式开启 pointer:true。'] }],
  ['messages.inbound', { type: 'array', description: '允许外部连接送入 Run 的命名消息和负载 schema', constraints: { maxItems: 64 } }],
  ['behaviors.modules[].capabilities.frameworkEvents', { type: 'array', description: '精确授予动作、动画、面板、外部消息及网页表面消息监听', constraints: { maxItems: 16 } }],
  ['behaviors.modules[].capabilities.projection', { type: 'array', description: '精确授予 scene.project 的视口和坐标源', constraints: { minItems: 1, maxItems: 16 }, conditions: ['每项为 {viewport,world:true} 或 {viewport,instance,mesh,joint}；视口必须配置摄像机。'] }],
  ['behaviors.modules[].program', { type: 'string', description: '不依附于模型的 JS/TS 程序标识', constraints: { pattern: '^[A-Za-z0-9_.-]{1,128}$' }, conditions: ['与 model 互斥，不可和场景实例重名，不能持有模型 refs。'] }],
  ['behaviors.modules[].capabilities.properties', { type: 'array', description: 'JS/TS 程序的显式属性授权', constraints: { minItems: 1, maxItems: 16 }, conditions: ['仅打包场景运行时；每项为 target/access。属性使用轨道目标语法，另外支持对已声明 textInput 的 text 授权。'] }],
  ['behaviors.modules[].capabilities.properties[].access', { type: 'string', description: '授权属性的访问模式', allowed: ['read', 'write', 'readWrite'] }],
  ['nativeFrame.modules[].properties', { type: 'array', description: '原生帧模块的显式属性授权', constraints: { minItems: 1, maxItems: 16 }, conditions: ['每项为 target/access；无隐式对象、控件或桌面访问。'] }],
  ['interaction.hairChains', { type: 'array', access: 'unsupported', description: '被动链不再属于 interaction；写项目根 jointChains。' }],
  ['jointChains[].joints', { type: 'array', description: '网格关节链，按父子顺序', constraints: { minItems: 1, maxItems: 16, uniqueItems: true },
    conditions: ['省略 tip 时至少需要 2 个关节。', '必须为绑定网格的连续关节；链与祖先的绑定及运行时缩放各轴距 1 不超过 1e-4。'] }],
  ['jointChains[].gravity', { type: 'array', description: '骨架空间重力加速度', default: [0, -9.81, 0], unit: 'rig-unit/s²', constraints: { length: 3, components: { minimum: -1000, maximum: 1000 } } }],
  ['jointChains[].dampingPerSecond', { type: 'number', description: '每秒阻尼系数', default: 5, unit: 's⁻¹', constraints: { minimum: 0, maximum: 1000 } }],
  ['jointChains[].maxSwingRadians', { type: 'number', description: '相对于参考姿态的最大摆角', default: Math.PI, unit: 'radian', constraints: { minimum: 0, maximum: Math.PI } }],
  ['materialUniformOverrides[].uniforms', { type: 'object', description: '指定实例和材质上的 uniform 值；未覆写的继承材质', conditions: ['类型和默认值由材质 shader 声明决定，查询不读取或编译 shader。'] }],
  ['textureBlits[].shader', { type: 'string', description: '工程相对的 Godot texture_blit 源（.shader 或 .gdshader）' }],
  ['textureBlits[].rect', { type: 'array', description: '目标零级纹理中从左上开始的像素矩形 [x,y,width,height]', unit: 'px', constraints: { length: 4 } }],
  ['textureBlits[].targetMip', { type: 'number', default: 0, description: '写入的目标 mip；矩形仍按基础纹理尺寸归一化',
    constraints: { integer: true, minimum: 0, maximum: 12 }, conditions: ['不得超过同尺寸目标纹理的 mip 链；非零写入不修改其它级别。'] }],
  ['textureBlits[].sources', { type: 'array', description: '按 hint_blit_source0…3 绑定的工程相对 TGA；空数组不绑定输入，采样未绑定槽得到白色', constraints: { minItems: 0, maxItems: 4 } }],
  ['textureBlits[].targets', { type: 'array', description: '供 COLOR0…3 写入的同尺寸目标 TGA；初始内容来自各文件', constraints: { minItems: 1, maxItems: 4 } }],
  ['textureBlitFormats[].texture', { type: 'string', description: '已被 blit 通道引用的工程相对 TGA，路径不能重复' }],
  ['textureBlitFormats[].format', { type: 'string', allowed: ['rgba8','rgba8_srgb','rgbah','rgbaf'],
    constraints: { required: true }, description: '线性 RGBA8、sRGB 编码 RGBA8、半精度浮点 RGBA、单精度浮点 RGBA；未声明的纹理默认 rgba8' }],
  ['textureBlitFormats[].initialColor', { type: 'array', description: '覆盖 TGA 像素的初始存储 RGBA 值；浮点格式可包含 HDR',
    constraints: { length: 4 }, conditions: ['四个有限分量；RGBA8 为 [0,1]，RGBAH 为 [-65504,65504]。'] }],
  ['material.shader', { type: 'string', description: '材质资产引用的工程相对 shader 文本，不是工程根键。' }],
  ['material.uniforms', { type: 'object', description: '材质资产的共享 uniform 覆写，不是工程根键。', conditions: ['须同时引用 shader，遵守其中声明的名字与类型；查询不读取或编译 shader。'] }],
  ['camera.projection', { type: 'string', default: projections[0], description: '传统镜头投影方式', apply: 'reload-scene', allowed: projections, conditions: [legacyCamera] }],
  ['camera.verticalSize', legacyHeight],
  ['camera.orthoHeight', legacyHeight],
  ['camera.fovYDegrees', { type: 'number', description: '透视镜头垂直 FOV', default: cameraDefaults.fovYDegrees, exclusiveMinimum: 0, exclusiveMaximum: fovLimit, unit: 'degree', apply: 'reload-scene', conditions: [legacyCamera, perspective] }],
  ['camera.near', { type: 'number', description: '镜头近裁剪面距离', default: cameraDefaults.near, exclusiveMinimum: 0, unit: 'world-unit', conditions: [legacyCamera, 'near 必须小于 far。'] }],
  ['camera.far', { type: 'number', description: '镜头远裁剪面距离', default: cameraDefaults.far, exclusiveMinimum: 0, unit: 'world-unit', conditions: [legacyCamera, 'far 必须大于 near。'] }],
  ['cameras[].projection', { type: 'string', description: '命名镜头投影方式（逐项必填）', allowed: projections, constraints: { required: true } }],
  ['viewports[].camera', { type: 'string', description: '视口的初始活动相机 ID', constraints: { required: true }, conditions: ['引用 cameras 中的 ID，每个表面视口恰有一个活动相机声明。'] }],
  ['deformation[].instance', { type: 'string', description: '应用蒙皮、rig 与动画的场景实例 ID', constraints: { required: true }, conditions: ['每个实例只能声明一项变形配置。'] }],
  ['attachments[].jointFromModel', { type: 'array', description: '将模型坐标变换到源关节空间的行优先 3×4 仿射', constraints: { length: 12, finite: true, nonsingular: true }, conditions: ['源关节必须属于声明的源变形网格；目标不得由其他变换所有者控制。'] }],
  ['display.surfaces[].extent.mode', { type: 'string', description: '固定尺寸或显示器范围', allowed: ['fixed', 'monitor'], platforms: desktop, conditions: ['wallpaper 必须使用 monitor，窗口层能力依平台及桌面环境。'] }],
  ['display.surfaces[].extent.width', { type: 'number', description: '固定表面宽度', unit: 'DIP', constraints: { integer: true, ...surfaceFixedDip }, platforms: desktop, conditions: ['只在 extent.mode 为 fixed 时可用，unit 要求 dip。'] }],
  ['display.surfaces[].extent.height', { type: 'number', description: '固定表面高度', unit: 'DIP', constraints: { integer: true, ...surfaceFixedDip }, platforms: desktop, conditions: ['只在 extent.mode 为 fixed 时可用，unit 要求 dip。'] }],
  ['ui.panels[].inSurface', { type: 'object', description: '将面板嵌在主表面并声明初始矩形', unit: 'DIP', platforms: desktop, conditions: ['主表面须普通不透明或受支持的透明 overlay；最多一个，不能再声明独立窗尺寸或边框。'] }],
  ['ui.panels[].transform.position', { type: 'array', description: '整板静态位置', default: [0, 0], unit: 'DIP (relative) / ratio (travel)', platforms: desktop, constraints: { length: 2, relative: propertyPosition, travel: { minimum: 0, maximum: 1 } }, conditions: [panelRoot, 'travel 只在支持的 Windows 整板位置上使用。'] }],
  ['ui.panels[].transform.scale', { type: 'array', description: '整板中心缩放倍率', default: [1, 1], unit: 'ratio', platforms: windows, constraints: { length: 2, components: propertyScale }, conditions: [panelRoot] }],
  ['ui.panels[].transform.rotation', { type: 'number', description: '整板中心旋转，正值顺时针', default: 0, unit: 'degree', platforms: windows, constraints: propertyRotation, conditions: [panelRoot] }],
  ['ui.panels[].transformMode', { type: 'string', description: '属性动画期间的面板交互策略', default: panelTransformModes[0], allowed: panelTransformModes, platforms: desktop, conditions: [panelRoot, '普通表面内嵌仅支持 live。'] }],
  ['panel.nodes[].pointer', { type: 'boolean', description: '面板源文件节点的应用内指针事件 opt-in，省略时禁用', allowed: [true], platforms: windows, conditions: ['panel.nodes[] 是面板源树中节点的目录别名，不是工程根键。须有匹配的脚本能力；不读取全局指针。'] }],
  ['propertyClips[].duration', { type: 'number', description: '片段总时长', unit: 's', exclusiveMinimum: 0, constraints: { maximum: 3600, required: true } }],
  ['propertyClips[].tracks[].target', { type: 'object', description: '轨道目标：panel、model 或 material 加 property', conditions: ['子节点位置不接受 travel；同一片段不能重复写同一属性，跨片段可复用。'] }],
  ['propertyClips[].tracks[].target.kind', { type: 'string', access: 'unsupported', description: '旧 kind/id/rect 作者语法已移除；kind 仍用于编译后目标。' }],
  ['presentation.bindings[].op', { type: 'string', description: '动作标记绑定的操作', unsupportedValues: removedPanelOps.slice(0, 2), conditions: ['按绑定种类验证字段和目标；旧面板专用轨迹改用 propertyClips 和 property.play。'] }],
  ['actions.plan.root.op', { type: 'string', description: '动作文件的计划节点操作（不在工程根内）', allowed: ['sequence', 'parallel', 'wait', 'emit', 'playUntilMarker'], unsupportedValues: ['flyPanel'], conditions: ['同样适用于 plan 内部节点。'] }],
  ['manifest.revision', { type: 'string', access: 'readonly', description: '编译生成的发布修订摘要，不是签名或作者输入。' }],
  ['manifest.renderQuality', { type: 'object', access: 'readonly', description: '从作者 rendering/profile 降低出的可选对象；作者只写 rendering。' }],
  ['manifest.tools', { type: 'array', access: 'readonly', description: '由 mcp.tools 和 actions.sources 生成的公开工具表。' }],
  ['manifest.propertyClips[].tracks[].target', { type: 'object', access: 'readonly', description: '编译目标包含解析后的 ID 和必要的槽位或三角范围。' }],
]);

// Keep the curated defaults and diagnostics above, and add the detailed
// variants, map entries and recursive shapes from the author catalog.
export const authorConfigFields: ReadonlyMap<string, ConfigField> = new Map([
  ...configFields, ...Object.entries(geometryConfigFields), ...Object.entries(materialConfigFields),
  ...Object.entries(panelConfigFields), ...Object.entries(projectConfigFields),
  ['panel.nodes[].pointer', configFields.get('panel.nodes[].pointer')!],
]);
export const authorConfigSources: Record<string, readonly string[]> = {
  ...Object.fromEntries(Object.keys(projectRootFields).map(key => [key, ['cli/app-pack.ts']])),
  ...geometryConfigSources, ...materialConfigSources, ...panelConfigSources, ...projectConfigSources,
  profiles:['cli/settings.ts','cli/app-pack.ts'], rendering:['cli/config-metadata.ts','cli/settings.ts'],
  environment:['cli/environment.ts','cli/app-pack.ts','player/views.hpp'],
  manifest:['cli/app-pack.ts','player/main.cpp','runtime-host/protocol.cpp'],
};
