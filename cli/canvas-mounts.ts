// SPDX-License-Identifier: MIT
import { createHash } from 'node:crypto';
import { readFileSync, statSync } from 'node:fs';
import { canvasShaderWrapper } from './render-canvas-shader';
import { createShaderInspector, createShaderPacker, shaderFloat, shaderUniformValue, wireShaderNumber,
  type CompiledShader, type ShaderToolOptions } from './render-shader';

export type CanvasBindings = {quads: Map<string, CompiledShader>; nodes: Map<string, Map<string, CompiledShader>>};
export type RawCanvasPanel = {id: string; shaders: unknown};
export type CanvasMotionIds = { lightKinds: ReadonlyMap<string,'point'|'directional'>; contourIds: ReadonlySet<string> };
const idPattern = /^[a-zA-Z0-9._:-]{1,96}$/;
function object(value: unknown, at: string, keys?: readonly string[]) {
  if (!value || typeof value !== 'object' || Array.isArray(value)) throw Error(`${at}: expected object`);
  const obj = value as Record<string, unknown>;
  if (keys) for (const key of Object.keys(obj)) if (!keys.includes(key)) throw Error(`${at}.${key}: unsupported field`);
  return obj;
}
function id(value: unknown, at: string) {
  if (typeof value !== 'string' || !idPattern.test(value)) throw Error(`${at}: expected portable canvas id`);
  return value;
}
function numbers(value: unknown, length: number, at: string) {
  if (!Array.isArray(value) || value.length !== length) throw Error(`${at}: expected ${length} numbers`);
  return value.map((v, i) => shaderFloat(v, `${at}[${i}]`));
}

export function compileCanvasMounts(root: string, rawQuads: unknown, rawLights: unknown, rawOccluders: unknown, rawProjection: unknown,
    panels: readonly RawCanvasPanel[],
    path: (raw: unknown, where: string) => string, hasSurface: (panel: string, node: string) => boolean,
    initialTextures: number, tools?: ShaderToolOptions) {
  const bindings: CanvasBindings = {quads: new Map(), nodes: new Map()};
  const quadGeometry = new Map<string,{w:number;h:number;componentBindable:boolean;webBindable:boolean;postBindable:boolean}>();
  if ((rawLights!==undefined||rawOccluders!==undefined||rawProjection!==undefined) && rawQuads===undefined)
    throw Error('canvasLights, canvasOccluders and canvasProjection require canvasItems');
  if (rawQuads === undefined && !panels.length) return {bindings, quadGeometry, lines: [], resources: [],
    motion:{lightKinds:new Map<string,'point'|'directional'>(),contourIds:new Set<string>()}};
  const inspect = createShaderInspector(root, tools);
  const pack = createShaderPacker(root, tools, {canvas_item: canvasShaderWrapper});
  const resources = new Map<string, Uint8Array>();
  const textures = new Map<string, number>();
  const lines: string[] = [];
  const sealedTexture = (raw:unknown, at:string) => {
    if (raw === undefined) return -1;
    const file = path(raw, at);
    if (!file.toLowerCase().endsWith('.tga') || statSync(file).size > 16 * 1024 * 1024)
      throw Error(`${at}: expected bounded top-left, uncompressed .tga`);
    const data = readFileSync(file);
    const name = `texture-${createHash('sha256').update(data).digest('hex')}.tga`;
    if (!textures.has(name)) {
      textures.set(name, initialTextures + textures.size);
      resources.set(name, data); lines.push(`sealed_texture ${name}`);
    }
    return textures.get(name)!;
  };
  const material = (row: Record<string,unknown>, at: string, child = false) => {
    const absolute = path(row.shader, `${at}.shader`);
    const shader = inspect({path: row.shader as string, absolute}, 'canvas_item');
    if (child && shader.screenSamplers?.length) throw Error(`${at}.shader: canvas screen readers require the primary viewport`);
    if (child && shader.canvasDestinationBlend) throw Error(`${at}.shader: canvas destination blend requires the primary viewport`);
    const program = pack(shader, 'canvas_item');
    resources.set(program.path, program.content);
    const texture = sealedTexture(row.texture,`${at}.texture`);
    const mapped=['normalTexture','specularTexture','specularShininess'].some(k=>Object.hasOwn(row,k));
    const normal=sealedTexture(row.normalTexture,`${at}.normalTexture`);
    const specular=sealedTexture(row.specularTexture,`${at}.specularTexture`);
    const spec=row.specularShininess===undefined?[1,1,1,1]:numbers(row.specularShininess,4,`${at}.specularShininess`);
    if(spec.some(v=>v<0||v>1))throw Error(`${at}.specularShininess: RGBA components must be within 0..1`);
    const color = row.color === undefined ? [] : numbers(row.color, 4, `${at}.color`);
    if (color.some(x => x < 0 || x > 1)) throw Error(`${at}.color: RGBA components must be within 0..1`);
    const overrides = row.uniforms === undefined ? {} : object(row.uniforms, `${at}.uniforms`);
    for (const name of Object.keys(overrides)) if (!shader.uniforms.some(u => u.name === name && u.scope !== 'global'))
      throw Error(`${at}.uniforms.${name}: expected reflected per-draw uniform (set globals in shaderGlobals)`);
    const values = shader.uniforms.flatMap(u => Object.hasOwn(overrides, u.name) ?
      shaderUniformValue(u.type, overrides[u.name], `${at}.uniforms.${u.name}`) : u.value);
    return {shader,mapped,prefix: `${program.path} ${texture}${mapped?` ${[normal,specular,...spec].map(wireShaderNumber).join(' ')}`:''}`, suffix: [Number(color.length > 0), ...color,
      shader.uniforms.length, ...values].map(wireShaderNumber).join(' ')};
  };
  const mask=(raw:unknown,at:string,min:number)=>{
    if (raw===undefined) return 1;
    if (typeof raw!=='number'||!Number.isInteger(raw)||raw<min||raw>65535)
      throw Error(`${at}: expected an integer in ${min}..65535`);
    return raw;
  };
  const boundedPoint=(raw:unknown,at:string)=>{
    const pair=numbers(raw,2,at);
    if(pair.some(n=>Math.abs(n)>32768)) throw Error(`${at}: expected coordinates within -32768..32768`);
    return pair;
  };
  const flag=(raw:unknown,at:string)=>{
    if (raw===undefined) return 1;
    if(typeof raw!=='boolean') throw Error(`${at}: expected boolean`);
    return Number(raw);
  };
  if (rawProjection!==undefined) {
    const p=object(rawProjection,'canvasProjection',['origin','zoom']);
    const origin=p.origin===undefined?[0,0]:boundedPoint(p.origin,'canvasProjection.origin');
    const zoom=p.zoom===undefined?1:shaderFloat(p.zoom,'canvasProjection.zoom');
    if(zoom<.125||zoom>8) throw Error('canvasProjection.zoom: expected .125..8');
    lines.push(`canvas_projection ${[...origin,zoom].map(wireShaderNumber).join(' ')}`);
  }
  const contourIds=new Set<string>();
  if (rawOccluders!==undefined) {
    if(!Array.isArray(rawOccluders)||rawOccluders.length<1||rawOccluders.length>8) throw Error('canvasOccluders: expected 1..8 contours');
    let total=0;
    for(const raw of rawOccluders){
      const row=object(raw,'canvasOccluders[]',['id','points','position','mask','enabled','sdf']);
      const name=id(row.id,'canvasOccluders[].id'),at=`canvasOccluders.${name}`;
      if(contourIds.has(name)) throw Error(`${at}: duplicate contour`);
      contourIds.add(name);
      if (!Array.isArray(row.points)||row.points.length<3||row.points.length>24||(total+=row.points.length)>64)
        throw Error(`${at}.points: expected 3..24 vertices, 64 total`);
      const points=row.points.map((p,i)=>boundedPoint(p,`${at}.points[${i}]`));
      let area=0;
      for(let i=0;i<points.length;i++){
        const [x,y]=points[i]! as [number,number];
        const [u,v]=points[(i+1)%points.length]! as [number,number];
        if(Math.hypot(x-u,y-v)<1/1024) throw Error(`${at}.points: degenerate edge`);
        area+=x*v-u*y;
      }
      if(Math.abs(area)<=1/1024) throw Error(`${at}.points: degenerate area`);
      const origin=row.position===undefined?[0,0]:boundedPoint(row.position,`${at}.position`);
      lines.push(`canvas_occluder ${name} ${[mask(row.mask,`${at}.mask`,0),flag(row.enabled,`${at}.enabled`),
        flag(row.sdf,`${at}.sdf`),points.length,...origin,...points.flat()].map(wireShaderNumber).join(' ')}`);
    }
  }
  const lightKinds=new Map<string,'point'|'directional'>();
  if (rawLights!==undefined) {
    if (!Array.isArray(rawLights)||rawLights.length<1||rawLights.length>8) throw Error('canvasLights: expected 1..8 lights');
    const ids=new Set<string>();
    for (const raw of rawLights) {
      const row=object(raw,'canvasLights[]');
      const light=id(row.id,'canvasLights[].id'), at=`canvasLights.${light}`;
      if (ids.has(light)) throw Error(`${at}: duplicate canvas light`);
      ids.add(light);
      const directional=row.kind==='directional';
      if (!directional&&row.kind!=='point') throw Error(`${at}.kind: expected directional or point`);
      const vector=directional?'direction':'position';
      object(raw,at,['id','kind','mask','color','energy','height','blend','enabled','shadowMask','shadowColor',
        vector,...(directional?[]:['size','texture'])]);
      lightKinds.set(light,directional?'directional':'point');
      const xy=numbers(row[vector],2,`${at}.${vector}`);
      if (xy.some(v=>Math.abs(v)>32768)||(directional&&Math.hypot(...xy)===0)) throw Error(`${at}.${vector}: invalid canvas light vector`);
      const height=row.height===undefined?0:shaderFloat(row.height,`${at}.height`);
      const energy=row.energy===undefined?1:shaderFloat(row.energy,`${at}.energy`);
      if (height<0||height>(directional?1:32768)||energy<0||energy>64) throw Error(`${at}: invalid canvas light height or energy`);
      const color=row.color===undefined?[1,1,1,1]:numbers(row.color,4,`${at}.color`);
      if (color.some(v=>v<0||v>1)) throw Error(`${at}.color: RGBA components must be within 0..1`);
      const blend=row.blend===undefined?0:['add','sub','mix'].findIndex(value=>value===row.blend);
      if (blend<0) throw Error(`${at}.blend: expected add, sub or mix`);
      const size=directional?[]:numbers(row.size,2,`${at}.size`);
      if (size.some(v=>v<1||v>32768)) throw Error(`${at}.size: expected point light width and height in 1..32768`);
      const texture=directional?[]:[sealedTexture(row.texture,`${at}.texture`)];
      const shadowMask=row.shadowMask===undefined?0:mask(row.shadowMask,`${at}.shadowMask`,0);
      const shadow=row.shadowColor===undefined?[0,0,0,0]:numbers(row.shadowColor,4,`${at}.shadowColor`);
      if(shadow.some(v=>v<0||v>1)) throw Error(`${at}.shadowColor: RGBA components must be within 0..1`);
      lines.push(`canvas_light_v2 ${light} ${row.kind} ${[mask(row.mask,`${at}.mask`,1),blend,...xy,height,energy,...color,...size,
        ...texture,flag(row.enabled,`${at}.enabled`),shadowMask,...shadow].map(wireShaderNumber).join(' ')}`);
    }
  }
  if (rawQuads !== undefined) {
    if (!Array.isArray(rawQuads) || rawQuads.length < 1 || rawQuads.length > 64) throw Error('canvasItems: expected 1..64 quads');
    for (const raw of rawQuads) {
      const row = object(raw,'canvasItems[]',['id','rect','shader','texture','uniforms','color','clip','transform','lightMask',
        'normalTexture','specularTexture','specularShininess']);
      const item = id(row.id,'canvasItems[].id');
      const at = `canvasItems.${item}`;
      if (bindings.quads.has(item)) throw Error(`${at}: duplicate canvas item`);
      const [x,y,w,h] = numbers(row.rect,4,`${at}.rect`) as [number,number,number,number];
      const matrix = row.transform === undefined ? [1,0,0,1,0,0] : numbers(row.transform,6,`${at}.transform`);
      matrix[4] = Math.fround(matrix[4]!+x); matrix[5] = Math.fround(matrix[5]!+y);
      if (!(w > 0 && w <= 8192 && h > 0 && h <= 8192) || matrix.some(n=>Math.abs(n)>32768) ||
          matrix[0]! * matrix[3]! === matrix[1]! * matrix[2]!) throw Error(`${at}: invalid quad size or affine`);
      const clip = row.clip === undefined ? [] : numbers(row.clip,4,`${at}.clip`);
      if (clip.some((n,i) => !Number.isInteger(n) || (i < 2 ? Math.abs(n)>32768 : n<1||n>8192)))
        throw Error(`${at}.clip: expected integer viewport clipping rectangle`);
      const {shader,prefix,suffix,mapped} = material(row,at);
      bindings.quads.set(item, shader);
      quadGeometry.set(item,{w,h,componentBindable:clip.length===0 && matrix[0]===1 && matrix[1]===0 && matrix[2]===0 && matrix[3]===1,
        webBindable:row.texture===undefined,postBindable:row.texture===undefined && !mapped && shader.canvasPostProcess===true});
      const lightMask=mask(row.lightMask,`${at}.lightMask`,0);
      const tag=lightMask===1?(mapped?'canvas_quad_maps':'canvas_quad'):
        `${mapped?'canvas_masked_quad_maps':'canvas_masked_quad'} ${lightMask}`;
      lines.push(`${tag} ${item} ${prefix} ${[w,h,...matrix,Number(clip.length>0),...clip].map(wireShaderNumber).join(' ')} ${suffix}`);
    }
  }
  let count=0;
  for (const panel of panels) {
    const materialNodes=object(panel.shaders,`ui.panels.${panel.id}.canvasShaders`);
    const map = new Map<string,CompiledShader>();
    bindings.nodes.set(panel.id,map);
    for (const [node,raw] of Object.entries(materialNodes)) {
      const at=`ui.panels.${panel.id}.canvasShaders.${node}`;
      if (++count>64 || !hasSurface(panel.id,id(node,at))) throw Error(`${at}: expected existing authored surface node (64 mounts maximum)`);
      const {shader,prefix,suffix,mapped}=material(object(raw,at,['shader','texture','uniforms','color',
        'normalTexture','specularTexture','specularShininess']),at,true);
      map.set(node,shader);
      lines.push(`${mapped?'canvas_node_maps':'canvas_node'} ${panel.id} ${node} ${prefix} ${suffix}`);
    }
    if (!map.size) throw Error(`ui.panels.${panel.id}.canvasShaders: expected at least one node`);
  }
  return {bindings, quadGeometry, lines, resources: [...resources].map(([path,content]) => ({path,content})), motion:{lightKinds,contourIds}};
}
