import {test,expect} from 'bun:test';
import {existsSync,mkdtempSync,readFileSync,readdirSync,renameSync,unlinkSync,writeFileSync,rmSync} from 'node:fs';
import {join,resolve} from 'node:path';import {tmpdir} from 'node:os';
import {initProject} from './init';import {compilePreview} from './preview-store';
import {decodeMesh,encodeMesh} from './mesh-codec';
import type {Mesh} from './mesh-edit';
import {compileScenePackage,validatePlayerCapabilities,validatePlayerManifest} from './app-pack';
import {makeCardProject} from '../scripts/card-project';
import {prepareSourcePreview} from './preview-trust';

test('a failed rebuild leaves the last renderable revision available; revisions are reusable',()=>{
  const work=mkdtempSync(join(tmpdir(),'domiro-cache-'));try{
    const source=join(work,'desk'),cache=join(work,'cache');initProject(source);
    const first=compilePreview(source,cache),mesh=join(source,'meshes','desk.mesh');const original=readFileSync(mesh);
    const changed=decodeMesh(original) as Mesh;for(const v of changed.vertices)v.position[0]+=2;writeFileSync(mesh,encodeMesh(changed));
    const second=compilePreview(source,cache);expect(second.revision).not.toBe(first.revision);const previous=readFileSync(second.scene,'utf8');
    writeFileSync(mesh,'{}');expect(()=>compilePreview(source,cache)).toThrow();expect(JSON.parse(readFileSync(first.manifest,'utf8')).revision).toBe(second.revision);expect(readFileSync(second.scene,'utf8')).toBe(previous);
    writeFileSync(mesh,original);expect(compilePreview(source,cache).scene).toBe(first.scene);
  }finally{rmSync(work,{force:true,recursive:true});}
});

test('prepared source preview verifies immutable revision bytes and the original project identity',()=>{
  const work=mkdtempSync(join(tmpdir(),'domiro-source-preview-'));
  try{
    const source=join(work,'source'),cache=join(work,'cache');initProject(source);
    expect(()=>prepareSourcePreview(source,source)).toThrow(/cache must be outside the project/);
    const prepared=prepareSourcePreview(source,cache);
    const built=compilePreview(source,prepared.cache,undefined,prepared.package);
    prepared.verifyPublishedRevision(built.directory);
    const extra=join(built.directory,'unexpected.dll');
    writeFileSync(extra,'not in the compiled inventory');
    expect(()=>prepared.verifyPublishedRevision(built.directory)).toThrow(/file inventory differs/);
    unlinkSync(extra);
    const original=readFileSync(built.scene);
    unlinkSync(built.scene); // Do not mutate the preview's separate hard-linked object.
    const altered=Buffer.from(original);altered[0]^=1;
    writeFileSync(built.scene,altered,{mode:0o600});
    expect(()=>prepared.verifyPublishedRevision(built.directory)).toThrow(/scene\.tri differs from compiler output/);
    writeFileSync(built.scene,original);
    renameSync(source,join(work,'original'));
    initProject(source);
    expect(()=>prepared.verifyPublishedRevision(built.directory)).toThrow(/project directory changed/);
  }finally{rmSync(work,{force:true,recursive:true});}
});

test('indexed previews still detect a same-size change past the first verification chunk after releasing buffers',()=>{
  const work=mkdtempSync(join(tmpdir(),'domiro-preview-index-'));
  try{
    const source=join(work,'source'),cache=join(work,'cache');initProject(source);
    const path=join(source,'scenes','desk.scene.json');
    const scene=JSON.parse(readFileSync(path,'utf8'));
    scene.instances=Array.from({length:1500},(_,i)=>({...scene.instances[0],id:'copy-'+i}));
    writeFileSync(path,JSON.stringify(scene));
    const prepared=prepareSourcePreview(source,cache);
    const built=compilePreview(source,cache,undefined,prepared.package);
    prepared.package.files.clear();
    prepared.verifyPublishedRevision(built.directory);
    const bytes=readFileSync(built.scene);
    expect(bytes.length).toBeGreaterThan(128*1024);
    unlinkSync(built.scene);
    bytes[bytes.length-1]^=1;
    writeFileSync(built.scene,bytes,{mode:0o600});
    expect(()=>prepared.verifyPublishedRevision(built.directory)).toThrow(/scene\.tri differs from compiler output/);
  }finally{rmSync(work,{force:true,recursive:true});}
});

test('preview publishes joint chains only after the native player attests support',()=>{
  const work=mkdtempSync(join(tmpdir(),'domiro-cache-chain-'));
  try{
    const source=join(work,'card'),cache=join(work,'cache');
    const player=process.env.DOMIRO_TEST_PLAYER ?? resolve(import.meta.dir,'../dist',process.platform==='win32'?'domiro-player.exe':'domiro-player');
    const validate:NonNullable<Parameters<typeof compilePreview>[2]>=(path,manifest)=>validatePlayerManifest(player,path,manifest);
    makeCardProject(source,'result','motion-only');
    const first=compilePreview(source,cache,validate);
    const previous=readFileSync(first.manifest,'utf8');
    const marker=join(source,'domiro.project.json');
    const project=JSON.parse(readFileSync(marker,'utf8'));
    const chain={instance:'courier',mesh:'arm.mesh',joints:['shoulder','elbow','hand']};
    writeFileSync(marker,JSON.stringify({...project,jointChains:[chain]}));
    const candidate=compileScenePackage(source);
    const stale:typeof validate=(path,manifest)=>{
      const checked=Bun.spawnSync([player,'--check-manifest',path],{timeout:15_000});
      if(checked.exitCode!==0)throw Error(checked.stderr.toString());
      const capabilities=JSON.parse(checked.stdout.toString());
      delete capabilities.jointChains;
      validatePlayerCapabilities(JSON.stringify(capabilities),manifest,player);
    };

    // A successfully parsed manifest is not enough when the feature attestation is absent.
    expect(()=>compilePreview(source,cache,stale,candidate)).toThrow(/does not validate packaged joint chains/);
    expect(readFileSync(first.manifest,'utf8')).toBe(previous);
    expect(readdirSync(join(cache,'revisions'))).toEqual([first.revision]);
    const empty=join(work,'fresh');
    expect(()=>compilePreview(source,empty,stale,candidate)).toThrow(/does not validate packaged joint chains/);
    expect(existsSync(join(empty,'current.json'))).toBe(false);
    expect(readdirSync(join(empty,'revisions'))).toEqual([]);

    const accepted=compilePreview(source,cache,validate,candidate);
    expect(accepted.revision).not.toBe(first.revision);
    expect(JSON.parse(readFileSync(accepted.manifest,'utf8')).revision).toBe(accepted.revision);
    const packaged=JSON.parse(readFileSync(join(accepted.directory,'app.manifest.json'),'utf8'));
    expect(packaged.interaction).toBeUndefined();
    expect(packaged.jointChains).toEqual([chain]);
    // Even a content-addressed revision already present on disk must be re-attested.
    expect(()=>compilePreview(source,cache,stale,candidate)).toThrow(/does not validate packaged joint chains/);
    expect(JSON.parse(readFileSync(accepted.manifest,'utf8')).revision).toBe(accepted.revision);
  }finally{rmSync(work,{force:true,recursive:true});}
},30_000);
