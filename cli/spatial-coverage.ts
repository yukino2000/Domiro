// SPDX-License-Identifier: MIT
// Godot 4.8 RenderingDevice scene_forward_aa_inc.glsl; evaluated on the
// actual rasterized sample and post-vertex model-space position.
const alphaHash = `
float domiro_alpha_hash_2d(vec2 p) {
  return fract(1.0e4 * sin(17.0*p.x + 0.1*p.y) * (0.1 + abs(sin(13.0*p.y + p.x))));
}
float domiro_alpha_hash_3d(vec3 p) {
  return domiro_alpha_hash_2d(vec2(domiro_alpha_hash_2d(p.xy),p.z));
}
float domiro_alpha_hash_threshold(vec3 pos,float scale) {
  float delta=max(length(dFdx(pos)),length(dFdy(pos)));
  float logScale=clamp(-log2(scale*delta),-64.0,64.0);
  vec2 scales=exp2(vec2(floor(logScale),ceil(logScale)));
  vec2 range=vec2(domiro_alpha_hash_3d(floor(scales.x*pos)),domiro_alpha_hash_3d(floor(scales.y*pos)));
  float t=fract(logScale), a=mix(range.x,range.y,t), m=min(t,1.0-t);
  float result = m <= 0.0 ? a : a < m ? a*a / (2.0*m*(1.0-m)) : a < 1.0-m ?
      (a-0.5*m)/(1.0-m) : 1.0-(1.0-a)*(1.0-a)/(2.0*m*(1.0-m));
  return clamp(result,0.00001,1.0);
}
`;
const alphaEdge = `
float domiro_alpha_edge(float inputAlpha, vec2 texelCoordinate, float edge) {
  vec2 dx=dFdx(texelCoordinate), dy=dFdy(texelCoordinate);
  float lod=max(0.0,0.5*log2(max(dot(dx,dx),dot(dy,dy))));
  inputAlpha *= 1.0 + 0.25*lod;
  return clamp((inputAlpha-edge)/max(fwidth(inputAlpha),0.0001)+0.5,0.0,1.0);
}
`;
export function spatialCoverageCode(flags: number, gl: boolean) {
  const scissor=(flags&1)!==0, hash=(flags&2)!==0, edge=(flags&4)!==0;
  return {
    declarations: `${scissor ? 'float domiro_alpha_scissor_threshold;\n' : ''}${hash ?
      `${gl ? '' : 'layout(location=15) in vec3 godotAlphaHashPosition;\n'}float domiro_alpha_hash_scale;\n${alphaHash}` : ''}${edge ?
      `float domiro_alpha_antialiasing_edge;\nvec2 domiro_alpha_texture_coordinate;\n${alphaEdge}` : ''}`,
    initialize: `${scissor ? 'domiro_alpha_scissor_threshold=1.0;\n' : ''}${hash ? 'domiro_alpha_hash_scale=1.0;\n' : ''}${edge ?
      'domiro_alpha_antialiasing_edge=0.0; domiro_alpha_texture_coordinate=vec2(0.0);\n' : ''}`,
    evaluate: `${scissor ? 'if (!(domiro_alpha >= domiro_alpha_scissor_threshold)) discard;\n' : ''}${hash ?
      // Evaluate the derivatives across the original quad, before a neighboring invocation is discarded.
      'if (!(domiro_alpha_hash_scale > 0.0) || isinf(domiro_alpha_hash_scale) || !(domiro_alpha >= hashThreshold)) discard;\n' : ''}${edge ?
      'domiro_alpha=edgeAlpha;\n' : scissor || hash ? 'domiro_alpha=1.0;\n' : ''}`,
    derivatives: `${hash ? 'float hashThreshold=domiro_alpha_hash_threshold(godotAlphaHashPosition,domiro_alpha_hash_scale);\n' : ''}${edge ?
      `float edgeAlpha=domiro_alpha_edge(domiro_alpha,domiro_alpha_texture_coordinate,${scissor ?
        'clamp(domiro_alpha_scissor_threshold+domiro_alpha_antialiasing_edge,0.0,1.0)' : 'domiro_alpha_antialiasing_edge'});\n` : ''}`,
  };
}
