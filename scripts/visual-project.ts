// Construct an editable integration fixture from the actual authored sample assets.
import {cpSync,mkdirSync,readFileSync,writeFileSync} from 'node:fs';import {join,resolve} from 'node:path';
export function makeVisualProject(dir:string){
  mkdirSync(dir);const base=resolve(import.meta.dir,'..');cpSync(join(base,'animation/example'),dir,{recursive:true});
  const note=JSON.parse(readFileSync(join(base,'ui-panel/example.panel.json'),'utf8'));writeFileSync(join(dir,'work.panel.json'),JSON.stringify(note));
  const actions=[['present','animation.play','start'],['open','panel.show','show'],['close','panel.hide','hide']];
  const channels=(k:string)=>[{name:'visual',target:k}];const schema={type:'object',additionalProperties:false,properties:{}};
  for(const [name,,marker] of actions)writeFileSync(join(dir,name+'.json'),JSON.stringify({format:'domiro.action/1',id:name,plan:{lane:'foreground',channels:channels(name),root:{op:'emit',marker}}}));
  const data={format:'domiro.project/1',application:{id:'domiro.visual-probe',entryScene:'tail.scene.json'},deformation:[{instance:'tail-01',rig:'tail.rig.json',skins:[{mesh:'tail.mesh.json',skin:'tail.skin.json'}],clips:{curl:'tail.clip.json'}}],ui:{panels:[{id:note.id,source:'work.panel.json'}]},actions:{sources:actions.map(([name])=>name+'.json')},mcp:{tools:actions.map(([name])=>({name,action:name,description:name,inputSchema:schema}))},presentation:{bindings:actions.map(([action,op,marker])=>({action,marker,op,...(op==='animation.play'?{instance:'tail-01',clip:'curl'}:{panel:note.id})}))}};
  writeFileSync(join(dir,'domiro.project.json'),JSON.stringify(data,null,2)+'\n');return data;
}
if(import.meta.main){const d=process.argv[2];if(!d)throw Error('expected new directory');makeVisualProject(resolve(d));}
