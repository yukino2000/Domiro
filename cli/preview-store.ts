import {createHash,randomUUID} from 'node:crypto';
import {chmodSync,constants,copyFileSync,existsSync,linkSync,lstatSync,mkdirSync,mkdtempSync,readFileSync,readdirSync,renameSync,rmSync,writeFileSync} from 'node:fs';
import {join,resolve} from 'node:path';
import {compileScenePackage,packageRuntimeFiles,scenePackageFileTree,type CompiledScenePackage} from './app-pack';
import {createFileVerifier} from './release-behavior';

function makeDir(path:string){mkdirSync(path,{recursive:true,mode:0o700});if(!lstatSync(path).isDirectory())throw Error(`invalid preview directory: ${path}`);}
/** The package compiler is shared with build. Publish a whole revision or retain the previous one. */
export function compilePreview(root:string, cache:string, validate?:(path:string, manifest:CompiledScenePackage['manifest'])=>void, prepared?:CompiledScenePackage){
  const {manifest:app,files,engine}=prepared??compileScenePackage(root),revision=app.revision;
  const runtime=packageRuntimeFiles(app,engine),tree=scenePackageFileTree(files.keys(),runtime);
  const store=resolve(cache),objects=join(store,'objects'),revisions=join(store,'revisions');makeDir(store);
  const marker=join(store,'.domiro-preview-store');
  if(!existsSync(marker)){
    if(readdirSync(store).length)throw Error('refusing to adopt a non-empty preview directory');
    try{writeFileSync(marker,'domiro.preview-store/2\n',{flag:'wx',mode:0o600});}catch(e){if((e as NodeJS.ErrnoException).code!=='EEXIST')throw e;}
  }
  const matches=createFileVerifier();
  function checkedFile(path:string,size:number,digest:string,executable=false){
    const entry=lstatSync(path);
    if(executable&&(entry.mode&0o7777)!==0o500)throw Error(`unsafe preview executable mode: ${path}`);
    if(!entry.isFile()||entry.size!==size||!matches(path,size,digest))throw Error(`corrupt preview object: ${path}`);
  }
  const markerBytes='domiro.preview-store/2\n';
  checkedFile(marker,markerBytes.length,createHash('sha256').update(markerBytes).digest('hex'));makeDir(objects);makeDir(revisions);
  const directory=join(revisions,revision), stage=mkdtempSync(join(revisions,'.preparing-'));
  try{
    for(const name of tree.keys())if(name)makeDir(join(stage,name));
    const inventory: {name:string;size:number;digest:string;executable?:boolean}[]=[];
    for(const [name,text] of files){
      const size=typeof text==='string'?Buffer.byteLength(text):text.byteLength;
      const digest=createHash('sha256').update(text).digest('hex'),object=join(objects,digest);
      inventory.push({name,size,digest});
      if(!existsSync(object)){
        const save=join(stage,'.object-'+randomUUID());writeFileSync(save,text,{flag:'wx',mode:0o600});
        try{linkSync(save,object);}catch(e){if((e as NodeJS.ErrnoException).code!=='EEXIST')throw e;}finally{rmSync(save);}
      }
      checkedFile(object,size,digest);linkSync(object,join(stage,name));
    }
    for(const {name,source,size,digest,executable} of runtime){
      // Executable mode belongs to the inode. Never share it with a same-byte authored asset.
      const object=join(objects,executable?`${digest}.exec`:digest);
      if(!existsSync(object)){
        // Never hard-link the trusted compiler cache to an editable preview.
        const save=join(stage,'.engine-'+randomUUID());
        copyFileSync(source,save,constants.COPYFILE_EXCL);
        if(executable)chmodSync(save,0o500);
        checkedFile(save,size,digest,executable);
        try{linkSync(save,object);}catch(e){if((e as NodeJS.ErrnoException).code!=='EEXIST')throw e;}finally{rmSync(save);}
      }
      checkedFile(object,size,digest,executable);
      linkSync(object,join(stage,name));
      inventory.push({name,size,digest,executable});
    }
    validate?.(join(stage,'app.manifest.json'),app);
    if(!existsSync(directory)){try{renameSync(stage,directory);}catch(e){if(!existsSync(directory))throw e;}}
    for(const [name,children] of tree){
      const path=join(directory,name);
      if(!lstatSync(path).isDirectory())throw Error(`invalid preview revision directory: ${path}`);
      const actual=readdirSync(path);
      if(actual.length!==children.size||actual.some(child=>!children.has(child)))
        throw Error(`unexpected preview revision inventory: ${path}`);
    }
    for(const {name,size,digest,executable} of inventory)checkedFile(join(directory,name),size,digest,executable);
  }finally{rmSync(stage,{recursive:true,force:true});}
  const manifest=join(store,'current.json'),value=JSON.stringify({format:'domiro.preview/2',revision,directory:`revisions/${revision}`})+'\n';
  if(existsSync(manifest)&&!lstatSync(manifest).isFile())throw Error('invalid preview revision pointer');
  if(!existsSync(manifest)||readFileSync(manifest,'utf8')!==value){const next=join(store,'.current-'+randomUUID());try{writeFileSync(next,value,{flag:'wx',mode:0o600});renameSync(next,manifest);}finally{rmSync(next,{force:true});}}
  return {revision,directory,scene:join(directory,'scene.tri'),manifest};
}
