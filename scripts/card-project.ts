// SPDX-License-Identifier: MIT
// Two authored uses of the same player, action pipeline and native controls.
import {mkdirSync,writeFileSync} from 'node:fs';
import {join,resolve} from 'node:path';
import { fixtureBytes } from './fixture-bytes';

type CardMode='full'|'motion-only'|'tree-only'|'scoped-cross-session';
export function makeCardProject(dir:string, variant:'result'|'conversation', mode:CardMode='full') {
  const motionOnly=mode==='motion-only';
  const scripted=mode==='full'||mode==='scoped-cross-session';
  const scoped=mode==='scoped-cross-session';
  mkdirSync(dir);
  const result=variant==='result';
  const panelId='feed';
  const title=result?'Task result':'Conversation';
  const heading=result?'Task completed':'Conversation history';
  const panel={
    id:panelId,title,root:{id:'body',type:'column',style:{padding:8,gap:8},children:[
      {id:'status',type:'text',label:heading,style:{height:28,fontSize:18}},
      ...(motionOnly ? [
        {id:'release',type:'text',label:'Marker-gated source-free deployment',style:{height:28}}
      ] : [
        {id:'records',type:'scrollList',style:{grow:1,basis:0},scroll:{axis:'vertical',bar:'auto',followEnd:true},
          templates:{record:{id:'record',type:'column',children:[
            {id:'recordText',type:'text',label:'…',style:{height:24}}
          ]}},children:[]},
        ...(scripted?[{id:'controls',type:'row',style:{height:36,gap:8},children:[
          {id:'note',type:'textInput',label:result?'Comment on result':'Compose message',style:{height:32,basis:0,grow:1}},
          {id:'accept',type:'button',label:'Accept',style:{height:32,width:84,shrink:0}}
        ]}]:[])
      ])
    ]}
  };
  const file=(leaf:string,value:unknown)=>writeFileSync(join(dir,leaf),fixtureBytes(value));
  // The pose marker cues a viewport-local reveal, not live bone tracking.
  // Right-handed XY, camera looks down -Z.
  const joints=['shoulder','elbow','hand'];
  const segments=[0,1,2];
  const vertices=segments.flatMap((x,i)=>[-1,1].map((sign)=>({
    id:`${joints[i]}-${sign===1?'upper':'lower'}`,position:[x,(i===2?0.16:0.11)*sign,0],weights:{[joints[i]]:1}
  })));
  const corners=(ids:string[])=>ids.map((vertex,i)=>({vertex,uv:[[0,0],[1,0],[1,1],[0,1]][i]}));
  file('arm.mesh',{format:'domiro.mesh/1',vertices,faces:segments.slice(0,2).map((i)=>({
    id:i?'forearm':'upper-arm',corners:corners([joints[i]+'-lower',joints[i+1]+'-lower',joints[i+1]+'-upper',joints[i]+'-upper'])
  }))});
  file('arm.model.json',{format:'domiro.model/1',meshes:['arm.mesh']});
  file('arm.scene.json',{format:'domiro.scene/1',instances:[{id:'courier',model:'arm.model.json'}]});
  file('arm.rig.json',{format:'domiro.rig/1',id:'arm',joints:joints.map((id,i)=>({id,parent:i?joints[i-1]:null,rest:{translation:[i?1:0,0,0]}}))});
  const affine=(x:number)=>[1,0,0,x,0,1,0,0,0,0,1,0,0,0,0,1];
  file('arm.skin.json',{format:'domiro.skin/1',rig:'arm',mesh:'arm.mesh',modelFromRig:affine(0),inverseBind:Object.fromEntries(joints.map((id,i)=>[id,affine(-i)]))});
  file('offer.clip.json',{format:'domiro.clip/1',rig:'arm',duration:1,markers:[{time:.35,name:'offered'}],tracks:[{joint:'elbow',rotation:[
    {time:0,value:[0,0,0,1]},{time:0.35,value:[0,0,Math.sin(Math.PI/12),Math.cos(Math.PI/12)]},{time:1,value:[0,0,0,1]}
  ]}]});
  const project={format:'domiro.project/1',application:{entryScene:'arm.scene.json'},deformation:[{instance:'courier',rig:'arm.rig.json',skins:[{mesh:'arm.mesh',skin:'arm.skin.json'}],clips:{offer:'offer.clip.json'}}],
    cameras:[{id:'stage',projection:'orthographic',eye:[1,0,5],target:[1,0,0],up:[0,1,0],orthoHeight:3}],viewports:[{id:'desktop',camera:'stage'}]};
  file('work.panel.json',panel);
  const name=result?'deliver_result':'open_conversation';
  const event=result?'result.comment':'conversation.submitted';
  const eventScope=scoped?{permission:'card.read',session:variant}:'current-user';
  const program='cardInput';
  const note={panel:panel.id,node:'note',property:'text'};
  const localEvents=[
    {panel:panel.id,node:'note',type:'entry.submit'},
    {panel:panel.id,node:'accept',type:'button.press'}
  ];
  if(scripted){
    writeFileSync(join(dir,'card-input.js'),`(self, refs) => ({
      onEvent(scene, {type, data}) {
        if (data.panel !== ${JSON.stringify(panel.id)} ||
            !((type === 'entry.submit' && data.node === 'note') ||
              (type === 'button.press' && data.node === 'accept'))) return;
        const target = ${JSON.stringify(note)};
        const text = scene.property.get(target);
        if (typeof text !== 'string' || !text.trim()) return;
        if (scene.event.publish(${JSON.stringify(event)}, {text})) scene.property.set(target, '');
      }
    })\n`);
  }
  const schema=(keys:string[])=>({type:'object',additionalProperties:false,properties:Object.fromEntries(keys.map(k=>[k,{type:'string'}])),...(keys.length?{required:keys}:{})});
  const bindings=[
    {action:name,marker:'show',op:'panel.show',panel:panel.id},
    {action:name,marker:'animate',op:'property.play',clip:'card-enter'},
    ...(motionOnly?[]:[
      {action:'put_record',marker:'mount',op:'panel.update',panel:panel.id,mutation:'putChild',target:'records',template:'record',keyArg:'key'},
      {action:'put_record',marker:'write',op:'panel.update',panel:panel.id,mutation:'setText',target:'records',keyArg:'key',node:'recordText',textArg:'text'}
    ]),
    {action:'hide_card',marker:'hide',op:'panel.hide',panel:panel.id}
  ];
  const emit=(marker:string)=>({op:'emit',marker});
  const actions=[
    {id:name,root:{op:'sequence',children:[emit('windup'),{op:'playUntilMarker',instance:'courier',clip:'offer',marker:'offered',timeoutMs:3000},emit('show'),emit('animate')]},args:[]},
    ...(motionOnly?[]:[{id:'put_record',root:{op:'sequence',children:[emit('mount'),emit('write')]},args:['key','text']}]),
    {id:'hide_card',root:emit('hide'),args:[]}
  ];
  for(const a of actions)file(a.id+'.json',{format:'domiro.action/1',id:a.id,plan:{lane:'foreground',channels:[],root:a.root}});
  const propertyClips=[{id:'card-enter',duration:.75,tracks:[{
    target:{panel:panel.id,property:'transform.position'},
    keys:[{time:0,value:[110,12]},{time:.16,value:[88,1]},{time:.58,value:[26,16]},{time:.75,value:[0,0]}]
  }]}];
  file('domiro.project.json',{...project,propertyClips,application:{...project.application,id:'domiro.'+variant+'-card'},
    display:{surfaces:[{id:'main',viewport:'desktop',layer:'regular',transparent:false,extent:{mode:'fixed',unit:'dip',width:640,height:460}}]},
    ui:{panels:[{id:panel.id,source:'work.panel.json',inSurface:{surface:'main',rect:[24,32,410,204]}}]},
    actions:{sources:actions.map(a=>a.id+'.json')},mcp:{tools:actions.map(a=>({name:a.id,action:a.id,description:a.id.replaceAll('_',' '),inputSchema:schema(a.args)}))},presentation:{bindings},
    ...(scripted?{
      behaviors:{modules:[{program,module:'card-input.js',capabilities:{localEvents,properties:[{target:note,access:'readWrite'}]}}]},
      events:{public:[
        {type:event,description:'Accepted nonblank note',visibility:'public',scope:eventScope,publisher:{program},payloadSchema:schema(['text'])},
        ...(scoped?[{type:'other.ready',description:'Other session ready',visibility:'public',
          scope:{permission:'card.read',session:'other'},publisher:{action:name,marker:'windup'},payload:{state:'ready'},
          payloadSchema:{type:'object',properties:{state:{enum:['ready']}},required:['state'],additionalProperties:false}}]:[])
      ]}
    }:{})});
}
if(import.meta.main){
  const [dir,v,mode,...extra]=process.argv.slice(2);
  const flags={
    '--motion-only':'motion-only','--tree-only':'tree-only','--scoped-cross-session':'scoped-cross-session'
  } as const;
  if(!dir||(v!=='result'&&v!=='conversation')||(mode!==undefined&&!Object.hasOwn(flags,mode))||extra.length)
    throw Error('usage: card-project.ts <new-dir> result|conversation [--motion-only|--tree-only|--scoped-cross-session]');
  makeCardProject(resolve(dir),v,mode?flags[mode as keyof typeof flags]:'full');
}
