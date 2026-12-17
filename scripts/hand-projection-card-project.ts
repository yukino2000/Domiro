// SPDX-License-Identifier: MIT
// bun scripts/hand-projection-card-project.ts <new-dir>
// One authored app: animation marker → project committed hand → place native card.
import {mkdirSync,writeFileSync} from 'node:fs';
import {join,resolve} from 'node:path';
import { fixtureBytes } from './fixture-bytes';

export const handCard = {
  width: 640, height: 460, rest: [36,308,240,124], gap: 12, point: [.15,0,0],
  viewport: 'stage', instance: 'courier', mesh: 'hand-card.mesh', joint: 'hand', markerTime: .7,
  orthoHeight: 4, cameraX: {front: 2, translated: 3},
} as const;

export function handProjectionCardFiles() {
  const files = new Map<string, string | Buffer>();
  const put = (name: string, value: object) => files.set(name, fixtureBytes(value));
  const {width,height,rest,gap,point,viewport,instance,mesh,joint,markerTime,orthoHeight,cameraX} = handCard;
  const [x,y,w,h] = rest;
  const panel = 'dispatch';
  const stage = 'main';
  const program = 'placeCard';
  const scope = {viewport,instance,mesh,joint};
  const anchor = {instance,mesh,joint,point};
  const position = {panel,property:'transform.position'};
  const draft = {panel,node:'reply',property:'text'};
  const joints = ['shoulder','elbow',joint];
  const vertices = joints.flatMap((id,i)=>[-1,1].map(sign=>({id:`${id}-${sign}`,position:[i,sign*(i===2?.17:.1),0],weights:{[id]:1}})));
  const corners = (ids: string[]) => ids.map((vertex,i)=>({vertex,uv:[[0,0],[1,0],[1,1],[0,1]][i]}));
  put(mesh,{format:'domiro.mesh/1',vertices,faces:joints.slice(0,2).map((id,i)=>({id,
    corners:corners([`${id}--1`,`${joints[i+1]}--1`,`${joints[i+1]}-1`,`${id}-1`])}))});
  put('hand-card.model.json',{format:'domiro.model/1',meshes:[mesh]});
  put('hand-card.scene.json',{format:'domiro.scene/1',instances:[{id:instance,model:'hand-card.model.json'}]});
  put('hand-card.rig.json',{format:'domiro.rig/1',id:'arm',joints:joints.map((id,i)=>({id,parent:i?joints[i-1]:null,rest:{translation:[i?1:0,0,0]}}))});
  const affine = (dx: number) => [1,0,0,dx,0,1,0,0,0,0,1,0,0,0,0,1];
  put('hand-card.skin.json',{format:'domiro.skin/1',rig:'arm',mesh,modelFromRig:affine(0),inverseBind:Object.fromEntries(joints.map((id,i)=>[id,affine(-i)]))});
  const clips = {offer:'hand-offer.clip.json',deliver:'hand-deliver.clip.json'};
  for (const [clip, filename] of Object.entries(clips)) {
    const half = (clip==='offer'?1:-1)*Math.PI/8;
    put(filename,{format:'domiro.clip/1',rig:'arm',duration:1,markers:[{name:'extended',time:markerTime}],tracks:[{joint:'elbow',rotation:[
      {time:0,value:[0,0,0,1]},{time:.45,value:[0,0,Math.sin(half),Math.cos(half)]},
    ]}]});
  }
  put('hand-card.panel.json',{id:panel,title:'Dispatch',root:{id:'content',type:'column',style:{padding:8,gap:4},children:[
    {id:'heading',type:'text',label:'Conversation',style:{height:22,fontSize:16}},
    {id:'body',type:'text',label:'Waiting for a dispatch',style:{height:22}},
    {id:'controls',type:'row',style:{height:34,gap:6},children:[
      {id:'reply',type:'textInput',label:'Reply',style:{height:32,grow:1,basis:0}},
      {id:'accept',type:'button',label:'Accept',style:{height:32,width:68,shrink:0}},
    ]},
  ]}});
  const emit = (marker: string) => ({op:'emit',marker});
  const sequence = (...children: object[]) => ({op:'sequence',children});
  const atHand = (clip: keyof typeof clips) => ({op:'playUntilMarker',instance,clip,marker:'extended',timeoutMs:3500});
  const show = (clip: keyof typeof clips) => sequence(atHand(clip),emit('heading'),emit('body'),emit('placement'));
  const tools = {open_chat:show('offer'),show_result:show('deliver'),reframe:emit('camera')};
  const fields = (properties: Record<string,object>) => ({type:'object',properties,required:Object.keys(properties),additionalProperties:false});
  const text = {type:'string'};
  const number = {type:'number'};
  const cardText = fields({heading:text,body:text});
  const modes = {open_chat:'conversation',show_result:'result'} as const;
  const actions = Object.entries(tools);
  const views = Object.entries(cameraX).map(([id,eyeX])=>({id,projection:'orthographic',orthoHeight,eye:[eyeX,0,5],target:[eyeX,0,0],up:[0,1,0]}));
  const observed = 'dispatch.anchor';
  const accepted = 'dispatch.accepted';
  const publicEvent = (type: string, publisher: object, payloadSchema: object) => ({type,visibility:'public',scope:'current-user',publisher,payloadSchema});
  for (const [id, root] of actions) put(`hand-card-${id}.action.json`,{format:'domiro.action/1',id,plan:{lane:'foreground',channels:[],root}});
  put('domiro.project.json',{
    format:'domiro.project/1',application:{id:'domiro.probe.hand-card',entryScene:'hand-card.scene.json'},
    display:{surfaces:[{id:stage,viewport,layer:'regular',transparent:false,extent:{mode:'fixed',unit:'dip',width,height}}]},
    cameras:views,viewports:[{id:viewport,camera:'front'}],
    deformation:[{instance,rig:'hand-card.rig.json',skins:[{mesh,skin:'hand-card.skin.json'}],clips}],
    ui:{panels:[{id:panel,source:'hand-card.panel.json',inSurface:{surface:stage,rect:rest}}]},
    actions:{sources:actions.map(([id])=>`hand-card-${id}.action.json`)},
    mcp:{tools:actions.map(([name])=>({name,action:name,description:name.replaceAll('_',' '),inputSchema:name==='reframe'?fields({}):cardText}))},
    presentation:{bindings:[...Object.keys(modes).flatMap(action=>[
      ...['heading','body'].map(target=>({action,marker:target,op:'panel.update',mutation:'setText',panel,target,textArg:target})),
      {action,marker:'placement',op:'panel.show',panel},
    ]),{action:'reframe',marker:'camera',op:'camera.activate',viewport,camera:'translated'}]},
    behaviors:{modules:[{program,module:'hand-card.js',capabilities:{
      frameworkEvents:Object.keys(modes).map(action=>({type:'action.completed',action})),projection:[scope],
      properties:[{target:position,access:'write'},{target:draft,access:'readWrite'}],
      localEvents:[{panel,node:'accept',type:'button.press'}],
    }}]},
    events:{public:[publicEvent(observed,{program},fields({mode:text,x:number,y:number,depth:number})),
      publicEvent(accepted,{program},fields({text})),
    ]},
  });
  // The cue follows playUntilMarker and reads committed state, not the clip's authored keys.
  files.set('hand-card.js',`() => {
  const position = ${JSON.stringify(position)};
  const draft = ${JSON.stringify(draft)};
  const modes = ${JSON.stringify(modes)};
  let motion = null;
  const clamp = (value, end) => Math.max(0, Math.min(value, end));
  return {
    onEvent(scene, {type, data}) {
      if (type === 'action.completed') {
        const hand = scene.project(${JSON.stringify(anchor)}, '${viewport}');
        if (!hand?.inside) return;
        const a = clamp(hand.x + ${gap}, ${width-w}) - ${x};
        const b = clamp(hand.y - ${h/2}, ${height-h}) - ${y};
        if (scene.property.set(position, [a, b])) {
          motion = {a, b, t: 0};
          scene.event.publish('${observed}', {mode: modes[data.action], x: hand.x, y: hand.y, depth: hand.depth});
        }
      } else if (type === 'button.press' && data.panel === '${panel}' && data.node === 'accept') {
        const value = scene.property.get(draft);
        if (typeof value === 'string' && value.trim() && scene.event.publish('${accepted}', {text: value})) {
          scene.property.set(draft, '');
        }
      }
    },
    fixedUpdate(scene, dt) {
      if (!motion) return;
      motion.t += dt;
      const t = clamp((motion.t - .22) / .62, 1);
      const k = 1 - t*t*(3 - 2*t);
      if (scene.property.set(position, [motion.a*k, motion.b*k]) && t === 1) motion = null;
    }
  };
}\n`);
  return files;
}

if (import.meta.main) {
  const [directory, ...extra] = process.argv.slice(2);
  if (!directory || extra.length) throw Error('usage: hand-projection-card-project.ts <new-dir>');
  const dir = resolve(directory);
  mkdirSync(dir);
  for (const [name, contents] of handProjectionCardFiles()) writeFileSync(join(dir,name),contents,{flag:'wx'});
}
