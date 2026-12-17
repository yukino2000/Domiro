import { mkdtempSync, readFileSync, rmSync, writeFileSync, existsSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { tmpdir } from 'node:os';
import { once } from 'node:events';
import { join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { initProject } from './init';
import { configSchema, listProject, needsRichRenderQuality, projectSettings } from './settings';
import { inspectScene } from './assets';
import { buildApp, compileScenePackage, validatePlayerManifest } from './app-pack';
import { splitEdge } from './mesh-edit';
import { applyMeshOp } from './mesh-authoring';
import { importGltf } from './import-gltf';
import { decodeMesh, encodeMesh } from './mesh-codec';
import { bakeRoomReflection } from './room-reflection-bake';
import { currentUserProfile } from './trust';
import { behaviorCommand } from './behavior';
import { compilePreview } from './preview-store';
import { watchCache, watchSourcePreview } from './watch-cache';
import { prepareSourcePreview } from './preview-trust';
import { invokeAction, requestRun, runControl } from './run-control';
import { serveMcp } from './mcp';
import {gpuDriver, rendererReport} from './gpu-diagnostic';
import sourcePackage from '../package.json';
import nativePackage from '../packaging/native.cjs';
import { installationDir, nativeExecutable } from './runtime-paths';

function packageJson(name: 'installation.json' | 'package.json') {
  return JSON.parse(readFileSync(join(installationDir, name), 'utf8'));
}

function probe(binary: string, args: string[], label: string, cwd?: string) {
  const child = spawnSync(binary, args, { cwd, encoding: 'utf8', windowsHide: true, maxBuffer: 4 * 1024 * 1024 });
  if (child.error) throw child.error;
  if (child.status !== 0) throw Error(`${label}: ${child.stderr.trim() || child.status || child.signal}`);
  return child;
}

const usage = `domiro init <directory>
domiro skill show    Print the full offline agent guide
domiro skill path    Print its absolute local path
domiro config schema [<key>]
domiro config list [--project <root>]
domiro config effective [--project <root>] [--profile <name>]
domiro config describe <key> [--project <root>] [--profile <name>]
domiro scene inspect [--project <root>]
domiro scene preview [--project <root>] [--profile <name>] [--cache <directory>] [--watch]
domiro scene cache --output <cache-directory> [--project <root>] [--profile <name>] [--watch]
domiro scene render --output <new.tga> [--backend cpu|gpu] [--gpu-backend auto|vulkan|opengl] [--project <root>] [--profile <name>]
domiro gpu info [--gpu-backend auto|vulkan|opengl]
domiro mesh inspect <file.mesh>
domiro mesh split-edge <file.mesh> <vertex-a> <vertex-b> <t> <new-id> [--output <new.mesh>]
domiro mesh edit <file.mesh> --op <operation-json> [--output <new.mesh>]
domiro import gltf <input.glb|input.gltf> <new-root>
domiro build --output <new-app-directory> [--project <root>] [--profile <name>]
domiro bake reflection --app <app.manifest.json> --origin <x,y,z> --output <new.tga>
domiro behavior preview [--project <root>] | behavior build --output <new-dir> [--project <root>]
domiro run <built-app> [--desktop] | runs list|status|stop | actions list|call|status|cancel
domiro run <built-app> --desktop --profile-frames <new-file> (Windows)
domiro profile frames <file> [--frames] (GUI and render-worker elapsed time; not GPU timing or scanout)
domiro runs status --run <id> [--resources | --instance <instance> --clip <clip>]
domiro runs watch --run <id> [--after <seq>]
domiro actions call <name> --run <id> [--args <json-object>] [--wait]
domiro runs connect --run <id> [--after <seq>] [--type <event>] [--read-only | --ticket-file <private-file>] [--attach]
domiro events list --run <id> [--ticket-file <private-file>]
domiro events grant --run <id> --permission <key> --session <id> --output <new-private-file>
domiro events revoke --run <id> --grant-id <grant-id>
domiro mcp --run <run-id>`;
class UsageError extends Error {}
function flags(args:string[], allowed:string[]) {
  const values:Record<string,string>=Object.create(null);
  for(let i=0;i<args.length;i+=2) {
    const flag=args[i], value=args[i+1];
    if(!allowed.includes(flag)||Object.hasOwn(values,flag)||!value||value.startsWith('--')) throw new UsageError(`invalid or repeated option: ${flag}`);
    values[flag]=value;
  }
  return values;
}
function meshResult(data: unknown, output?: string) {
  if (!output) return data;
  if (!output.endsWith('.mesh')) throw new UsageError('expected --output <new.mesh>');
  writeFileSync(output, encodeMesh(data), {flag:'wx'});
  return {output:resolve(output)};
}
async function command(argv:string[]) {
  const [verb,sub,...args]=argv;
  if((verb==='-h'||verb==='--help')&&argv.length===1) { console.log(usage); return; }
  if (verb==='skill') {
    if (args.length || (sub!=='path' && sub!=='show')) throw new UsageError('expected domiro skill show | path');
    const file = fileURLToPath(new URL('../skills/domiro/SKILL.md', import.meta.url));
    const text = readFileSync(file, 'utf8');
    if (sub==='path') console.log(file);
    else process.stdout.write(text);
    return;
  }
  if ((verb==='--version'||verb==='-v')&&argv.length===1) {
    console.log(existsSync(join(installationDir,'installation.json'))?packageJson('package.json').version:sourcePackage.version);
    return;
  }
  if (verb==='--package-info'&&argv.length===1) return packageJson('installation.json');
  if (verb==='native') { nativePackage.main(installationDir,argv.slice(1)); return; }
  if (verb==='init' && sub && !args.length) {
    const project = initProject(sub);
    console.error('Agent guide: domiro skill show (full text) or domiro skill path (local file).');
    return project;
  }
  if(verb==='gpu'&&sub==='info') {
    const driver=gpuDriver(flags(args,['--gpu-backend'])['--gpu-backend']);
    const child=probe(nativeExecutable('domiro-player'),['--gpu-info','--gpu-backend',driver],'GPU probe');
    return {scope:'device-probe',renderer:rendererReport(child.stdout,driver)};
  }
  const watchingScene=verb==='scene'&&(sub==='cache'||sub==='preview')&&args.includes('--watch');
  const connects=verb==='runs'&&sub==='connect';
  if(watchingScene||(verb==='runs'&&sub==='watch')||connects||(verb==='actions'&&sub==='call'&&args.includes('--wait'))) {
    const controller=new AbortController();
    const stop=()=>controller.abort();
    process.on('SIGINT',stop); process.on('SIGTERM',stop); process.stdout.once('close',stop);
    if(watchingScene||connects) process.stdout.on('error',stop);
    try {
      const emit=async(frame:unknown)=>{
        if(controller.signal.aborted) return;
        try {
          if(!process.stdout.write(JSON.stringify(frame)+'\n')) await once(process.stdout,'drain',{signal:controller.signal});
        }catch(error) { if(!controller.signal.aborted) throw error; }
      };
      if(watchingScene){
        args.splice(args.indexOf('--watch'),1);
        const f=flags(args,['--project','--profile',sub==='preview'?'--cache':'--output']);
        if(sub==='cache'&&!f['--output'])throw new UsageError('expected --output');
        const player=nativeExecutable('domiro-player');
        if(sub==='preview') return await watchSourcePreview(f['--project']??'.',f['--cache'],player,controller.signal,emit,f['--profile']);
        return await watchCache(f['--project']??'.',f['--output'],player,controller.signal,emit,f['--profile']);
      }
      return await runControl(argv,{signal:controller.signal,emit});
    }finally{
      process.off('SIGINT',stop);process.off('SIGTERM',stop);process.stdout.off('close',stop);
      if(watchingScene||connects) process.stdout.off('error',stop);
    }
  }
  if(verb==='run'||verb==='runs'||verb==='actions'||verb==='events'||verb==='profile') return runControl(argv);
  if(verb==='behavior') return behaviorCommand(argv.slice(1));
  if(verb==='mcp') {
    const run=flags(argv.slice(1),['--run'])['--run']; if(!run) throw new UsageError('expected --run');
    return serveMcp(run,requestRun,invokeAction);
  }
  if(verb==='import'&&sub==='gltf'&&args.length===2) return importGltf(args[0],args[1]);
  if(verb==='bake'&&sub==='reflection') {
    const f=flags(args,['--app','--origin','--output']);
    if(!f['--app']||!f['--origin']||!f['--output']) throw new UsageError('bake reflection requires --app, --origin and --output');
    const values=f['--origin'].split(',');
    if(values.length!==3||values.some(x=>!/^[-+]?(?:\d+(?:\.\d*)?|\.\d+)(?:e[-+]?\d+)?$/i.test(x.trim())||!Number.isFinite(Math.fround(Number(x)))))
      throw new UsageError('--origin requires three finite world coordinates, for example 0,1.5,-2');
    return bakeRoomReflection({app:resolve(f['--app']),origin:[Number(values[0]),Number(values[1]),Number(values[2])],
      output:resolve(f['--output']),player:nativeExecutable('domiro-player')});
  }
  if(verb==='config') {
    if(sub==='schema') {
      if(args.length>1||args[0]?.startsWith('--')) throw new UsageError('expected at most one setting key');
      return configSchema(args[0]);
    }
    if(sub==='list') return listProject(flags(args,['--project'])['--project']??'.');
    if(sub==='effective'||sub==='describe') {
      const key=sub==='describe'?args.shift():undefined;
      if(sub==='describe'&&(!key||key.startsWith('--'))) throw new UsageError('expected a setting key');
      const f=flags(args,['--project','--profile']);
      return projectSettings(f['--project']??'.',key,f['--profile']);
    }
  }
  if(verb==='build') {
    const f=flags(argv.slice(1),['--project','--profile','--output']);
    if(!f['--output']) throw new UsageError('expected --output');
    return buildApp(f['--project']??'.',f['--output'],f['--profile']);
  }
  if(verb==='scene'&&(sub==='cache'||sub==='preview')) {
    const preview=sub==='preview', option=preview?'--cache':'--output';
    const f=flags(args,['--project','--profile',option]);
    if(!preview&&!f[option])throw new UsageError('expected --output');
    const root=f['--project']??'.', profile=f['--profile'];
    const prepared=preview?prepareSourcePreview(root,f[option],undefined,profile):undefined;
    const cache=prepared?.cache??f[option];
    const installed=nativeExecutable('domiro-player');
    const packageData=prepared?.package??compileScenePackage(root,{profile});
    const built=compilePreview(root,cache,(path,manifest)=>validatePlayerManifest(installed,path,manifest),packageData);
    if(!preview)return built;
    prepared?.verifyPublishedRevision(built.directory);
    return runControl(['run',built.directory,'--desktop']);
  }
  if(verb==='mesh'&&sub==='inspect'&&args.length===1) return decodeMesh(readFileSync(args[0]));
  if(verb==='mesh'&&sub==='edit'&&args.length>=3) {
    const [file,...opts]=args, f=flags(opts,['--op','--output']);
    if(!f['--op']) throw new UsageError('expected --op with a JSON object');
    const data=applyMeshOp(decodeMesh(readFileSync(file)),JSON.parse(f['--op']));
    return meshResult(data,f['--output']);
  }
  if(verb==='mesh'&&sub==='split-edge'&&args.length>=5) {
    const [file,a,b,t,id,...opts]=args, out=flags(opts,['--output'])['--output'];
    const data=splitEdge(decodeMesh(readFileSync(file)),a,b,Number(t),id);
    return meshResult(data,out);
  }
  if(verb==='scene'&&['inspect','render'].includes(sub)) {
    const f=flags(args,sub==='inspect'?['--project']:['--project','--profile','--backend','--gpu-backend','--output']), project=f['--project']??'.';
    if(sub==='inspect') return inspectScene(project);
    const {manifest,files}=compileScenePackage(project,{profile:f['--profile'],webSurfaces:'deny'});
    const backend=f['--backend']??'gpu';if(backend!=='cpu'&&backend!=='gpu') throw new UsageError('expected --backend cpu or gpu');
    if(backend==='cpu' && f['--gpu-backend']) throw new UsageError('--gpu-backend requires GPU rendering');
    if(manifest.shaderPrograms && backend!=='gpu') throw Error('authored shaders require --backend gpu');
    const driver=gpuDriver(f['--gpu-backend']);
    if(backend==='cpu' && needsRichRenderQuality(manifest.renderQuality)) throw Error('this render quality requires --backend gpu');
    const out=f['--output']; if(!out) throw new UsageError('expected --output');
    const folder=mkdtempSync(join(tmpdir(),'domiro-frame-'));
    try {
      const image=join(folder,'frame.tga');for(const [name,data] of files)writeFileSync(join(folder,name),data,{flag:'wx'});
      const binary=nativeExecutable('domiro-player');
      if(!existsSync(binary))throw Error(`missing native player: ${binary}`);
      const path=join(folder,'app.manifest.json');
      validatePlayerManifest(binary,path,manifest);
      const gpuArgs=backend==='gpu'?['--gpu-backend',driver]:[];
      const argv=['--render-manifest',path,'--backend',backend,...gpuArgs,'--output',image];
      const child=probe(binary,argv,'renderer',folder);
      const renderer=backend==='gpu'?rendererReport(child.stderr,driver):undefined;
      writeFileSync(out,readFileSync(image),{flag:'wx'});return {output:resolve(out),backend:`native-${backend}`,...(renderer?{renderer}:{})};
    } finally {rmSync(folder,{force:true,recursive:true});}
  }
  throw new UsageError('unknown or incomplete command');
}
try {
  const result=await command(process.argv.slice(2));
  if(result!==undefined) console.log(JSON.stringify(result,null,2));
} catch(error) {
  console.error(error instanceof Error?error.message:String(error));
  if(error instanceof UsageError) console.error(usage);
  process.exitCode=error instanceof UsageError?2:1;
}
