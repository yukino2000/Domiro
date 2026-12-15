// SPDX-License-Identifier: MIT
import { shaderUniformAccess, type ShaderModeWrapper, type ShaderTexture } from './render-shader';
import { canvasContours } from './render-canvas-contours';

export type CanvasCodegen = {
  globals: { vertex?: string; fragment?: string };
  stages: { vertex?: string; fragment?: string; light?: string };
  flags: Readonly<Record<string, boolean | number | string>>;
  textures?: readonly ShaderTexture[];
};

// This std140 ABI is shared by both native canvas backends. All user statements
// and helper declarations come from upstream ShaderCompiler output.
export function canvasStageSources(c: CanvasCodegen, backend: 'gl' | 'vk' = 'vk') {
  const gl = backend === 'gl';
  const shaded = c.flags.canvasLighting !== 'unshaded';
  const lightOnly = c.flags.canvasLighting === 'light_only';
  const normalMap = c.flags.canvasNormalMap === true;
  const normal = c.flags.canvasNormal === true || normalMap;
  const specular = c.flags.canvasSpecular === true;
  const vertexSpace = c.flags.canvasVertexSpace;
  const custom = c.flags.canvasCustomLight === true;
  // std140 and sampler counts mirror runtime/canvas_item_gpu.hpp.
  const slots = 8;
  const screenCount = c.textures?.length ?? 0;
  const screen = screenCount === 0 ? '' : gl
    ? Array.from({length: screenCount}, (_, i) => `uniform sampler2D domiroScreen${i};\n`).join('')
    : `layout(set=0,binding=3) uniform sampler2D canvas_screen[4];\n` +
      Array.from({length: screenCount}, (_, i) => `#define domiroScreen${i} canvas_screen[${i}]\n`).join('');
  const lighting = `
${gl ? '' : 'layout(set=0,binding=2) '}uniform sampler2D canvas_cookies[${slots}];
vec4 cookie(int i, vec2 uv) {
  switch (i) {
${Array.from({length: slots}, (_, i) => `    case ${i}: return textureLod(canvas_cookies[${i}],uv,0.0);`).join('\n')}
    default: return vec4(0.0);
  }
}
vec3 safe_normalize(vec3 v) {
  float square = dot(v,v);
  return square > 0.0 ? v * inversesqrt(square) : vec3(0.0);
}
vec3 canvas_normal_light(vec3 albedo, vec3 light_color) {
  if (!domiro_normal_used) return light_color*albedo;
  vec3 direction=domiro_light_direction;
  float ndl=max(dot(domiro_normal,direction),0.0);
  vec3 contribution=albedo*ndl;
  if (domiro_specular_used) {
    vec3 half_direction=safe_normalize(vec3(0,0,1)+direction);
    float gloss=exp2(15.0*domiro_specular_shininess.a+1.0)*0.25;
    float blinn=pow(max(dot(domiro_normal,half_direction),0.0),gloss)*(gloss+8.0)/(8.0*3.14159265358979);
    contribution+=domiro_specular_shininess.rgb*blinn/max(4.0*max(domiro_normal.z,0.0)*ndl,0.75);
  }
  return light_color*contribution;
}
${custom ? `void authored_light() { ${c.stages.light ?? ''} }` : ''}
vec4 apply_canvas_lights(vec4 base) {
  vec4 out_color = base;
  float illumination = 0.0;
  for (int i=0; i<int(canvas.target_pixel_size.z); ++i) {
    CanvasLight entry = canvas.lights[i];
    int operation = int(entry.location_height_mode.w);
    domiro_light_is_directional = operation < 3;
    vec3 location = entry.location_height_mode.xyz;
    domiro_light_energy = entry.color_energy.a;
    if (domiro_light_is_directional) {
      domiro_light_position = vec3(0.0);
      domiro_light_direction = safe_normalize(mix(vec3(location.xy,0.0),vec3(0.0,0.0,1.0),location.z));
      domiro_light_color = entry.color_energy;
    } else {
      vec2 tex_uv = (domiro_vertex-location.xy) / entry.cookie_size.xy + vec2(0.5);
      if (any(lessThan(tex_uv,vec2(0.0))) || any(greaterThanEqual(tex_uv,vec2(1.0)))) continue;
      domiro_light_position = location;
      domiro_light_direction = safe_normalize(location-domiro_light_vertex);
      domiro_light_color = cookie(i,tex_uv);
      domiro_light_color.rgb *= entry.color_energy.rgb;
    }
    domiro_shadow_modulate = vec4(1.0);
    ${custom ? 'domiro_light = vec4(0.0); authored_light();' :
      `domiro_light = domiro_light_color;
    domiro_light.rgb = canvas_normal_light(base.rgb,domiro_light.rgb * (domiro_light_is_directional ? 1.0 : domiro_light_energy));`}
    vec2 ray = domiro_light_is_directional ? location.xy : location.xy-domiro_shadow_vertex;
    if (canvas_shadow(domiro_shadow_vertex, ray, domiro_light_is_directional ? 1e20 : 1.0, int(entry.cookie_size.z))) {
      vec4 shadow = canvas.shadow_colors[i];
      domiro_light = vec4(shadow.rgb*domiro_shadow_modulate.rgb,shadow.a*domiro_light.a);
    }
    int blend = operation % 3;
    if (blend == 0) out_color.rgb += domiro_light.rgb * domiro_light.a;
    else if (blend == 1) out_color.rgb -= domiro_light.rgb * domiro_light.a;
    else out_color.rgb = mix(out_color.rgb,domiro_light.rgb,domiro_light.a);
    illumination += domiro_light.a;
  }
  ${lightOnly ? 'out_color.a *= illumination;' : ''}
  return out_color;
}
`;
  const common = `#version ${gl ? '330 core' : '450'}
${gl ? '' : 'layout(set=0,binding=0) '}uniform sampler2D domiro_texture;
struct CanvasLight { vec4 color_energy; vec4 location_height_mode; vec4 cookie_size; };
layout(std140${gl ? '' : ',set=0,binding=1'}) uniform CanvasUniforms {
  uvec4 domiroUniformBits[16];
  vec4 matrix_columns;
  vec4 translation_size;
  vec4 color;
  vec4 screen_and_origin;
  vec4 texture_and_time;
  vec4 target_pixel_size;
  CanvasLight lights[${slots}];
  vec4 projection;
  vec4 shadow_colors[8];
  vec4 contour_ranges[8];
  vec4 contour_edges[64];
  vec4 material_inputs;
  vec4 specular_shininess;
} canvas;
#define DOMIRO_UNIFORM_SLOTS canvas.domiroUniformBits
${shaderUniformAccess}
#define domiro_texture_pixel_size canvas.texture_and_time.xy
#define domiro_time canvas.texture_and_time.z
#define domiro_screen_pixel_size canvas.screen_and_origin.xy
vec2 domiro_vertex, domiro_uv;
vec4 domiro_color;
`;
  return {
    vert: `${common}
${gl ? '' : 'layout(location=0) '}out vec2 canvas_uv;
${gl ? '' : 'layout(location=1) '}out vec4 canvas_color;
${gl ? '' : 'layout(location=2) '}out vec2 canvas_vertex;
#define domiro_model_matrix mat4(vec4(canvas.matrix_columns.xy,0,0),vec4(canvas.matrix_columns.zw,0,0),vec4(0,0,1,0),vec4(canvas.translation_size.xy,0,1))
#define domiro_canvas_matrix mat4(vec4(canvas.projection.z,0,0,0),vec4(0,canvas.projection.z,0,0),vec4(0,0,1,0),vec4(canvas.projection.xy,0,1))
#define domiro_screen_matrix mat4(vec4(domiro_screen_pixel_size.x*2,0,0,0),vec4(0,domiro_screen_pixel_size.y*2,0,0),vec4(0,0,1,0),vec4(-1,-1,0,1))
#define domiro_vertex_id ${gl ? 'gl_VertexID' : 'gl_VertexIndex'}
#define domiro_instance_id ${gl ? 'gl_InstanceID' : 'gl_InstanceIndex'}
// The upstream non-attribute quad path explicitly initializes these three inputs to zero.
const vec4 domiro_quad_attribute_zero = vec4(0.0);
${c.globals.vertex ?? ''}
void authored_vertex() { ${c.stages.vertex ?? ''} }
void main() {
  const vec2 corners[4] = vec2[4](vec2(0,0),vec2(0,1),vec2(1,1),vec2(1,0));
  domiro_uv = corners[domiro_vertex_id];
  domiro_vertex = domiro_uv * canvas.translation_size.zw;
  domiro_color = canvas.color;
  ${vertexSpace==='world' ? 'domiro_vertex = (domiro_model_matrix * vec4(domiro_vertex,0,1)).xy;' : ''}
  authored_vertex();
  vec4 p = ${vertexSpace==='world'||vertexSpace==='skip'?'':'domiro_model_matrix * '}vec4(domiro_vertex,0,1);
  p = domiro_canvas_matrix * p;
  canvas_uv = domiro_uv;
  canvas_color = domiro_color;
  canvas_vertex = p.xy;
  gl_Position = vec4((p.xy - canvas.screen_and_origin.zw) * canvas.target_pixel_size.xy * 2.0 - 1.0,0,1);
  ${gl ? 'gl_Position.y = -gl_Position.y; gl_Position.z = -1.0;' : ''}
}
`,
    frag: `${common}
${screen}${gl ? '' : 'layout(location=0) '}in vec2 canvas_uv;
${gl ? '' : 'layout(location=1) '}in vec4 canvas_color;
${gl ? '' : 'layout(location=2) '}in vec2 canvas_vertex;
layout(location=0) out vec4 canvas_output;
${gl ? 'layout(origin_upper_left) in vec4 gl_FragCoord;' : ''}
#define domiro_fragcoord vec4(gl_FragCoord.xy+canvas.screen_and_origin.zw,gl_FragCoord.zw)
#define domiro_screen_uv (domiro_fragcoord.xy * domiro_screen_pixel_size)
${gl ? '' : 'layout(set=0,binding=4) '}uniform sampler2D domiro_normal_texture;
${gl ? '' : 'layout(set=0,binding=5) '}uniform sampler2D domiro_specular_texture;
vec4 domiro_specular_shininess;
bool domiro_normal_used, domiro_specular_used;
vec3 domiro_normal;
vec3 domiro_normal_map;
float domiro_normal_map_depth;
// The current mounts sample the whole source texture; a viewport clip does not crop source UV.
const vec4 domiro_region_rect = vec4(0.0,0.0,1.0,1.0);
vec3 domiro_light_vertex;
vec2 domiro_shadow_vertex;
vec4 domiro_shadow_modulate;
vec4 domiro_light, domiro_light_color;
vec3 domiro_light_position, domiro_light_direction;
float domiro_light_energy;
bool domiro_light_is_directional;
${canvasContours}
${c.globals.fragment ?? ''}
void authored_fragment() { ${c.stages.fragment ?? ''} }
${shaded ? lighting : ''}
void main() {
  domiro_vertex = canvas_vertex;
  domiro_uv = canvas_uv;
  domiro_color = canvas_color * texture(domiro_texture,domiro_uv);
  domiro_light_vertex = vec3(canvas_vertex,0.0);
  domiro_shadow_vertex = canvas_vertex;
  domiro_normal = vec3(0.0,0.0,1.0);
  domiro_normal_used = ${normal?'true':'false'} || canvas.material_inputs.x!=0.0;
  domiro_specular_used = ${specular?'true':'false'} || (domiro_normal_used && (canvas.material_inputs.y!=0.0||canvas.specular_shininess.a<1.0));
  if (canvas.material_inputs.x!=0.0) {
    domiro_normal.xy=texture(domiro_normal_texture,domiro_uv).xy*vec2(2,-2)-vec2(1,-1);
    domiro_normal.z=sqrt(max(0.0,1.0-dot(domiro_normal.xy,domiro_normal.xy)));
  }
  domiro_specular_shininess = domiro_specular_used ? texture(domiro_specular_texture,domiro_uv)*canvas.specular_shininess : vec4(1.0);
  domiro_normal_map_depth = 1.0;
  ${normalMap ? 'domiro_normal_map = vec3(0.0,0.0,1.0);' : ''}
  authored_fragment();
  ${normalMap ? 'domiro_normal = mix(vec3(0,0,1), domiro_normal_map * vec3(2,-2,1) - vec3(1,-1,0), domiro_normal_map_depth);' : ''}
  ${shaded ? `if (domiro_normal_used) {
    domiro_normal.xy = mat2(normalize(canvas.matrix_columns.xy),normalize(canvas.matrix_columns.zw)) * domiro_normal.xy;
    domiro_normal = safe_normalize(domiro_normal);
  }` : ''}
  ${shaded ? 'domiro_color = apply_canvas_lights(domiro_color);' : ''}
  vec4 color = clamp(domiro_color,0.0,1.0);
  canvas_output = ${!c.flags.canvasBlend||c.flags.canvasBlend==='mix' ? 'vec4(color.rgb * color.a,color.a)' : 'color'};
}
`,
  };
}

export const canvasShaderWrapper: ShaderModeWrapper = {
  stages: ['vertex', 'fragment', 'light'],
  globals: ['vertex', 'fragment'],
  textures: true,
  resource(codegen, where) {
    if (typeof codegen.flags.usesTime !== 'boolean') throw Error(`${where}: missing canvas compiler time flag`);
    const lighting = codegen.flags.canvasLighting;
    if ((lighting !== 'lit' && lighting !== 'unshaded' && lighting !== 'light_only') ||
        typeof codegen.flags.canvasCustomLight !== 'boolean' || typeof codegen.flags.canvasNormal !== 'boolean')
      throw Error(`${where}: use the updated Godot canvas compiler with lighting reflection`);
    const blend = codegen.flags.canvasBlend;
    if (typeof blend !== 'string' || !['mix','add','sub','mul','premul_alpha','disabled'].includes(blend))
      throw Error(`${where}: use the updated Godot canvas compiler with blend reflection`);
    const {vert, frag} = canvasStageSources(codegen);
    const gl = canvasStageSources(codegen, 'gl');
    return {meta: {usesTime: codegen.flags.usesTime ? '1' : '0', canvas_lighting: lighting, canvas_topology: 'godot_quad',
      ...(blend==='mix' ? {} : {canvas_blend: blend})}, stages: [
      {backend: 'vk', name: 'vertex', variant: 0, kind: 'vert', source: vert},
      {backend: 'vk', name: 'fragment', variant: 0, kind: 'frag', source: frag},
      {backend: 'gl', name: 'vertex', variant: 0, kind: 'vert', source: gl.vert},
      {backend: 'gl', name: 'fragment', variant: 0, kind: 'frag', source: gl.frag},
    ]};
  },
};
