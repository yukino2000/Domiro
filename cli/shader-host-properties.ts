// SPDX-License-Identifier: MIT
import { shaderUniformValue, shaderUniformWidths, wireShaderNumber, wireShaderType, type CompiledShader, type ShaderDiscrete,
  type ShaderUniform, type ShaderUniformComponent, type ShaderUniformType } from './render-shader';

export const shaderHostKeys = ['fogVolume','sky','canvasItem','particleEmitter','textureBlit','shaderGlobal','panel'] as const;
export type ShaderHost = typeof shaderHostKeys[number];
export type HostUniformProperty = {kind:'shader.uniform'; host:ShaderHost; id:string; node?:string; name:string;
  components:1|2|3|4; scalar?:ShaderDiscrete; columns?:2|3|4};
export const shaderGlobalNamePattern = /^[A-Za-z_][A-Za-z0-9_]{0,95}$/;
export type ShaderGlobals = ReadonlyMap<string,{type:ShaderUniformType; value:ShaderUniformComponent[]}>;
export type ShaderPropertyInventory = {
  globals: ShaderGlobals;
  hosts: ReadonlyMap<ShaderHost,ReadonlyMap<string,CompiledShader>>;
  panels: ReadonlyMap<string,ReadonlyMap<string,CompiledShader>>;
};

export function reflectedUniformType(declarations:readonly ShaderUniform[], name:string, scopes:readonly string[], where:string):ShaderUniformType {
  const declared=declarations.find(u=>u.name===name);
  if(!declared)throw Error(`${where}: uniform ${JSON.stringify(name)} is not declared by the shader`);
  if(!scopes.includes(declared.scope))throw Error(`${where}: uniform ${JSON.stringify(name)} requires ${declared.scope} scope`);
  return declared.type;
}

export function parseShaderGlobals(raw:unknown, at:string):ShaderGlobals {
  if(!raw || typeof raw!=='object' || Array.isArray(raw))throw Error(`${at}: expected a named shader global object`);
  const rows=Object.entries(raw).sort(([a],[b])=>a<b?-1:a>b?1:0);
  if(!rows.length||rows.length>128)throw Error(`${at}: expected 1 to 128 shader globals`);
  return new Map(rows.map(([name,row])=>{
    if(!shaderGlobalNamePattern.test(name))throw Error(`${at}: invalid shader global name ${JSON.stringify(name)}`);
    const where=`${at}.${name}`;
    if(!row||typeof row!=='object'||Array.isArray(row)||Object.keys(row).some(key=>key!=='type'&&key!=='value'))
      throw Error(`${where}: expected a shader global type and value`);
    const {type,value}=row;
    if(typeof type!=='string'||!Object.hasOwn(shaderUniformWidths,type))
      throw Error(`${where}.type: expected an admitted shader uniform type (${Object.keys(shaderUniformWidths).join(', ')})`);
    const typed=type as ShaderUniformType;
    return [name,{type:typed,value:shaderUniformValue(typed,value,`${where}.value`)}];
  }));
}

export function validateShaderGlobals(inventory:ShaderPropertyInventory, materials:readonly {shader?:CompiledShader}[]=[]):void {
  const used=new Set<string>();
  const inspect=(shader?:CompiledShader)=>{
    for(const uniform of shader?.uniforms??[]){
      if(uniform.scope!=='global')continue;
      if(inventory.globals.get(uniform.name)?.type!==uniform.type)
        throw Error(`shaderGlobals.${uniform.name}: missing project value or type differs from shader declaration`);
      used.add(uniform.name);
    }
  };
  for(const host of inventory.hosts.values())for(const shader of host.values())inspect(shader);
  for(const panel of inventory.panels.values())for(const shader of panel.values())inspect(shader);
  for(const material of materials)inspect(material.shader);
  for(const name of inventory.globals.keys())if(!used.has(name))throw Error(`shaderGlobals.${name}: not declared by any used shader`);
}

export function shaderGlobalRecords(globals:ShaderGlobals):string[] {
  return Array.from(globals,([name,{type,value}])=>`shader_global ${name} ${wireShaderType(type)} ${value.map(wireShaderNumber).join(' ')}`);
}
