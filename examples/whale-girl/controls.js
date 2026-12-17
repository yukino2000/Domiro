() => {
  const offset = {shaderGlobal:'whale_offset',property:'value'};
  const turn = {shaderGlobal:'whale_turn',property:'value'};
  const box = component => ({component,property:'rect'});
  const tab = canvasItem => ({canvasItem,property:'uniforms.tab'});
  const body = box('body'), rotateBox = box('rotate'), moveBox = box('move');
  const rotateTab = tab('rotateTool'), moveTab = tab('moveTool');
  const keys = {ArrowLeft:false,ArrowRight:false,ArrowUp:false,ArrowDown:false};
  const opposite = {ArrowUp:'ArrowDown',ArrowDown:'ArrowUp',ArrowLeft:'ArrowRight',ArrowRight:'ArrowLeft'};
  const clamp = (x,lo,hi) => Math.max(lo,Math.min(hi,x));
  const hidden = [0,0,0,0];
  let width=0, height=0, scale=1, cx=0, cy=0, yaw=0, pitch=0;
  let rotate=false, move=false, drag=false, oldX=0, oldY=0;
  let hover='', grace=0, visible=false, age=0, gait=0;
  let lastRotate=0, lastMove=0, lastX=-999, lastY=-999, lastRadius=-1;
  let layout=false, changed=false;

  // Orthographic view, world pivot (0,2.5,0). Keep the same world offset on resize.
  function resize(w,h) {
    if (w===width && h===height) return;
    const dx=width ? (cx-width/2)/scale : 11.98;
    const dy=height ? (cy-height/2)/scale : 4.53;
    width=w; height=h; scale=h/15.6;
    cx=w/2+dx*scale; cy=h/2+dy*scale;
    layout=changed=true;
  }
  function stop() {
    keys.ArrowLeft=keys.ArrowRight=keys.ArrowUp=keys.ArrowDown=false;
    age=0;
  }

  function onEvent(scene,{type,data:d}) {
    if (type==='input.key') {
      if (d.phase==='cancel') stop();
      else if (move && d.phase==='down') {
        // Last press owns its axis. Releasing it cannot resurrect a stale
        // opposite direction, even when the old key-up was delayed.
        keys[opposite[d.key]]=false;
        keys[d.key]=true;
      } else if (d.phase==='up') keys[d.key]=false;
      return;
    }
    if (type!=='input.pointer') return;
    if (d.phase==='resize') { resize(d.width,d.height); return; }
    if (d.phase==='enter') { hover=d.component; grace=0; }
    if (d.phase==='leave' && hover===d.component) { hover=''; grace=0.22; }
    if (d.button!=='left') return;
    if (d.phase==='click') {
      if (d.component==='rotate') {
        rotate=!rotate;
        if (!rotate) { yaw=pitch=0; changed=true; }
      }
      if (d.component==='move') { move=!move; stop(); }
    }
    if (d.component!=='body' || !rotate) return;
    if (d.phase==='down') { drag=true; oldX=d.x; oldY=d.y; }
    if (drag && d.phase==='drag') {
      yaw=(yaw+(d.x-oldX)*1.4/scale)%(2*Math.PI);
      pitch=clamp(pitch+(d.y-oldY)*1.1/scale,-1.39626,1.39626);
      oldX=d.x; oldY=d.y; changed=true;
    }
    if (d.phase==='up' || d.phase==='cancel') drag=false;
  }
  function fixedUpdate(scene,dt) {
    if (!width) return;
    const dx=keys.ArrowRight-keys.ArrowLeft, dy=keys.ArrowDown-keys.ArrowUp;
    const moving=!!(dx||dy);
    age=moving ? age+dt : 0;
    // Match the planted-foot stride lengths of the two clips, in world units/s.
    const speed= moving ? 1.4+2.4*clamp((age-0.35)/0.65,0,1) : 0;
    if (moving || changed || gait) {
      const step=speed*dt*scale*(dx && dy ? Math.SQRT1_2 : 1);
      const rx=Math.min(width/2,scale*(rotate ? 2.75 : 1.78)+4);
      const ry=Math.min(height/2,scale*2.78+4);
      const x=clamp(cx+dx*step,rx,width-rx);
      const y=clamp(cy+dy*step,ry,Math.max(ry,height-ry-52));
      const walking=moving && (x!==cx || y!==cy);
      const next=walking ? (speed>2.5 ? 2 : 1) : 0;
      if (next!==gait) { scene.callAction('stride',{gait:next}); gait=next; }
      if (!rotate) {
        const heading=walking ? Math.atan2(dx,dy) : 0;
        if (heading!==yaw) { yaw=heading; changed=true; }
      }
      if (x!==cx || y!==cy || changed) {
        cx=x; cy=y;
        scene.property.set(offset,[(cx-width/2)/scale-11.98,4.53-(cy-height/2)/scale,0]);
        if (changed) {
          // One rigid reference for both the vertex shader and all hair chains.
          const sy=Math.sin(yaw/2), cyaw=Math.cos(yaw/2), sx=Math.sin(pitch/2), cp=Math.cos(pitch/2);
          scene.property.set(turn,[cyaw*sx,sy*cp,-sy*sx,cyaw*cp]);
        }
        layout=true; changed=false;
      }
    }
    if (grace>0) grace-=dt;
    const show=!!hover || drag || grace>0;
    const a=rotate ? 2 : hover==='rotate' ? 1 : 0;
    const b=move ? 2 : hover==='move' ? 1 : 0;
    if (a!==lastRotate) { scene.property.set(rotateTab,[a,0]); lastRotate=a; }
    if (b!==lastMove) { scene.property.set(moveTab,[b,1]); lastMove=b; }
    if (!layout && show===visible) return;
    layout=false;
    const x=Math.round(cx), y=Math.round(cy);
    const radius=Math.ceil((1.62+1.04*Math.abs(Math.sin(yaw)*Math.sin(pitch)))*scale);
    const top=Math.ceil(2.72*scale);
    const moved=x!==lastX || y!==lastY || radius!==lastRadius;
    if (moved) {
      scene.property.set(body,[x-radius,y-top,2*radius,2*top]);
      lastX=x; lastY=y; lastRadius=radius;
    }
    if (show && (!visible || moved)) {
      const left=x-radius>=110 ? x-radius-106 : x+radius-2;
      const row=clamp(y-Math.round(1.4*scale),4,height-104);
      scene.property.set(rotateBox,[left,row,108,48]);
      scene.property.set(moveBox,[left,row+48,108,48]);
    } else if (!show && visible) {
      scene.property.set(rotateBox,hidden);
      scene.property.set(moveBox,hidden);
    }
    visible=show;
  }
  return {onEvent,fixedUpdate};
}
