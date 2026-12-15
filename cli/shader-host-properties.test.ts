// SPDX-License-Identifier: MIT
import { expect, test } from 'bun:test';
import { parseShaderGlobals, reflectedUniformType, shaderGlobalRecords, validateShaderGlobals } from './shader-host-properties';
import type { CompiledShader } from './render-shader';

const declared: CompiledShader = {mode:'sky',usesVertex:false,uniforms:[{name:'tint',scope:'global',type:'vec3',value:[]}]};

test('a global shader parameter has an exact project type and no host-local override', () => {
  const globals=parseShaderGlobals({tint:{type:'vec3',value:[.25,0,1]}},'project');
  const inventory={globals,hosts:new Map([['sky' as const,new Map([['environment',declared]])]]),panels:new Map()};
  validateShaderGlobals(inventory);
  expect(shaderGlobalRecords(globals)).toEqual(['shader_global tint 3 0.25 0 1']);
  expect(() => validateShaderGlobals({...inventory,globals:new Map()})).toThrow(/missing project value/);
  expect(() => validateShaderGlobals({...inventory,globals:parseShaderGlobals({tint:{type:'float',value:1}},'project')})).toThrow(/type differs/);
  expect(() => validateShaderGlobals({...inventory,hosts:new Map()})).toThrow(/not declared by any used shader/);
  expect(() => reflectedUniformType(declared.uniforms,'tint',['material'],'sky.property')).toThrow(/requires global scope/);
  expect(() => reflectedUniformType(declared.uniforms,'missing',['material'],'sky.property')).toThrow(/not declared/);
});

test('the declared numeric subset rejects wrong arity, invalid names, unknown types and float underflow', () => {
  expect(() => parseShaderGlobals({x:{type:'vec2',value:[1]}},'project')).toThrow(/vec2 tuple/);
  expect(() => parseShaderGlobals({x:{type:'mat3',value:[1]}},'project')).toThrow();
  expect(() => parseShaderGlobals({x:{type:'unknown',value:1}},'project')).toThrow();
  expect(() => parseShaderGlobals({'x.y':{type:'float',value:1}},'project')).toThrow(/invalid shader global name/);
  expect(() => parseShaderGlobals({x:{type:'float',value:1e-100}},'project')).toThrow(/underflow/);
});
