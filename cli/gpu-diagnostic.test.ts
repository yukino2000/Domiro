import {expect,test} from 'bun:test';
import {gpuDriver,rendererReport} from './gpu-diagnostic';
const report=(backend:string,reason='',software='no')=>`backend=${backend}\r\ninterface=native\r\nvendor=vendor\r\nrenderer=adapter\r\nversion=1.0\r\nknown_software=${software}\r\nfallback_reason=${reason}\r\n`;
test('only genuine device unavailability can explain an automatic OpenGL result',()=>{
  expect(rendererReport(report('vulkan'),'auto').backend).toBe('vulkan');
  expect(rendererReport(report('opengl','vulkan_no_hardware'),'auto').fallbackReason).toBe('vulkan_no_hardware');
  expect(()=>rendererReport(report('opengl'),'auto')).toThrow();
  expect(()=>rendererReport(report('opengl','shader_compile_error'),'auto')).toThrow();
  expect(()=>rendererReport(report('opengl','vulkan_no_hardware'),'vulkan')).toThrow();
  expect(()=>rendererReport(report('vulkan','vulkan_no_hardware'),'auto')).toThrow();
});
test('ambiguous or software diagnostics cannot certify a hardware frame',()=>{
  expect(()=>rendererReport(report('vulkan','','yes'),'vulkan')).toThrow();
  expect(()=>rendererReport('driver initialized Vulkan','vulkan')).toThrow();
  expect(()=>rendererReport(report('vulkan')+report('opengl'),'auto')).toThrow();
  expect(rendererReport(report('opengl'),'opengl').device).toBe('adapter');
  expect(()=>gpuDriver('gpu')).toThrow();
});
