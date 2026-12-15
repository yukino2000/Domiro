// End-to-end check, deliberately starts the distributed binaries, not imported TS modules.
import assert from 'node:assert/strict';
import {mkdtempSync,mkdirSync,readFileSync,writeFileSync,rmSync} from 'node:fs';
import {join,resolve} from 'node:path';
import {tmpdir} from 'node:os';
import {createHash} from 'node:crypto';
const bin=resolve(process.argv[2]??join(import.meta.dir,'../dist/domiro'+(process.platform==='win32'?'.exe':'')));
const tmp=mkdtempSync(join(tmpdir(),'domiro-delivery-')), source=join(tmp,'source workspace'),app=join(tmp,'exported app');
const active:string[]=[];
function exec(args:string[],input?:string) {
  const r=Bun.spawnSync(args,{cwd:tmp,stdin:input===undefined?'ignore':Buffer.from(input),stdout:'pipe',stderr:'pipe',timeout:30000});
  if(r.exitCode!==0) throw Error(`${args.join(' ')}: ${r.stderr.toString()} (exit ${r.exitCode})`);
  return r.stdout.toString();
}
const cli=(...args:string[])=>JSON.parse(exec([bin,...args]));
try{
  cli('init',source);
  const marker=join(source,'domiro.project.json'), project=JSON.parse(readFileSync(marker,'utf8'));
  mkdirSync(join(source,'actions'));
  writeFileSync(join(source,'actions','pause.json'),JSON.stringify({format:'domiro.action/1',id:'model.pause',op:'wait',durationMs:2000}));
  writeFileSync(marker,JSON.stringify({...project,actions:{sources:['actions/pause.json']},mcp:{tools:[{name:'inspect_pause',action:'model.pause',description:'Wait for a fixed interval',inputSchema:{type:'object',properties:{},additionalProperties:false}}]}}));
  const scene=cli('scene','inspect','--project',source); assert.equal(scene.counts.triangles,12);
  // Compare the explicitly requested CPU reference on each side; GPU parity is measured separately.
  const reference=join(tmp,'preview.tga'); cli('scene','render','--project',source,'--backend','cpu','--output',reference);
  const manifest=cli('build','--project',source,'--output',app); assert.equal(manifest.tools[0].name,'inspect_pause');
  rmSync(source,{recursive:true});
  const image=join(tmp,'export.tga');
  const player=join(app,'domiro-player'+(process.platform==='win32'?'.exe':''));
  exec([player,'--render-manifest',join(app,'app.manifest.json'),'--backend','cpu','--output',image]);
  const pixels=readFileSync(image); assert.deepEqual(pixels,readFileSync(reference));
  let opaque=0;for(let i=21;i<pixels.length;i+=4) if(pixels[i]===255)opaque++;
  assert(opaque>0 && opaque<pixels.readUInt16LE(12)*pixels.readUInt16LE(14));
  for(let n=0;n<2;n++){const status=cli('run',app);active.push(status.runId);assert.equal(status.kind,'headless');}
  const [a,b]=active;assert.notEqual(a,b);assert(active.every(id=>cli('runs','list').runs.some((s:any)=>s.runId===id)));
  const req=[{id:1,method:'initialize',params:{protocolVersion:'2025-11-25',capabilities:{},clientInfo:{name:'domiro-acceptance',version:'1'}}},{method:'notifications/initialized'},{id:2,method:'tools/list'},{id:3,method:'tools/call',params:{name:'inspect_pause',arguments:{}}}].map(x=>JSON.stringify({jsonrpc:'2.0',...x})).join('\n')+'\n';
  const rows=exec([bin,'mcp','--run',a],req).trim().split('\n').map(s=>JSON.parse(s));
  const result=(id:number)=>rows.find(row=>row.id===id)?.result;
  assert.equal(result(2).tools[0].name,'inspect_pause');
  const completed=result(3).structuredContent;assert.equal(completed.state,'completed');
  assert.equal(cli('actions','status','--run',a,'--execution',completed.executionId).state,'succeeded');
  assert.throws(()=>cli('actions','status','--run',b,'--execution',completed.executionId));
  const admitted=cli('actions','call','inspect_pause','--run',a);
  assert.notEqual(admitted.executionId,completed.executionId);
  assert.equal(admitted.state,'running');
  assert.equal(cli('actions','cancel','--run',a,'--execution',admitted.executionId).state,'cancelled');
  assert.equal(cli('actions','status','--run',a,'--execution',admitted.executionId).state,'cancelled');
  console.log(JSON.stringify({project:scene.projectId,triangles:scene.counts.triangles,opaquePixels:opaque,previewEqualsExport:true,tgaSha256:createHash('sha256').update(pixels).digest('hex'),twoDistinctRuns:true,mcpNaturalCompletion:true,cliAdmissionThenCancel:true},null,2));
}finally{
  try{for(const runId of active.reverse())cli('runs','stop','--run',runId);}finally{rmSync(tmp,{recursive:true,force:true});}
}
