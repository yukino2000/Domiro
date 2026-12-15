// SPDX-License-Identifier: MIT
// Analytic bounded 2D contours: exact hard segment visibility, and the signed
// distance of the union of authored contour functions (even-odd interiors).
export const canvasContours = `
float canvas_cross(vec2 a, vec2 b) { return a.x*b.y-a.y*b.x; }
vec2 domiro_screen_uv_to_sdf(vec2 uv) { return uv * canvas.projection.z * domiro_screen_pixel_size; }
vec2 domiro_sdf_to_screen_uv(vec2 p) { return p / (canvas.projection.z * domiro_screen_pixel_size); }
float domiro_texture_sdf(vec2 p) {
  vec2 q = p * canvas.projection.z;
  float result = length(1.0/domiro_screen_pixel_size);
  for (int i=0; i<int(canvas.projection.w); ++i) {
    vec4 range = canvas.contour_ranges[i];
    if (range.w == 0.0) continue;
    bool inside = false;
    float nearest = length(1.0/domiro_screen_pixel_size);
    for (int e=int(range.x); e<int(range.x+range.y); ++e) {
      vec4 row=canvas.contour_edges[e];
      vec2 a=row.xy, b=row.zw, ab=b-a, aq=q-a;
      float edge_length_squared=dot(ab,ab);
      float k=edge_length_squared>0.0?clamp(dot(aq,ab)/edge_length_squared,0.0,1.0):0.0;
      nearest=min(nearest,length(aq-ab*k));
      if ((a.y>q.y)!=(b.y>q.y) && q.x<a.x+ab.x*(q.y-a.y)/ab.y) inside=!inside;
    }
    result=min(result,inside?-nearest:nearest);
  }
  return result / canvas.projection.z;
}
vec2 domiro_texture_sdf_normal(vec2 p) {
  float delta=0.5/canvas.projection.z;
  vec2 x=vec2(delta,0.0), y=vec2(0.0,delta);
  vec2 gradient=vec2(domiro_texture_sdf(p+x)-domiro_texture_sdf(p-x),domiro_texture_sdf(p+y)-domiro_texture_sdf(p-y));
  float magnitude=length(gradient);
  return magnitude>0.0 ? gradient/magnitude : vec2(0.0);
}
bool canvas_shadow(vec2 from, vec2 ray, float limit, int mask) {
  if (mask == 0) return false;
  for (int i=0; i<int(canvas.projection.w); ++i) {
    vec4 range=canvas.contour_ranges[i];
    if ((int(range.z)&mask)==0) continue;
    for (int e=int(range.x); e<int(range.x+range.y); ++e) {
      vec4 row=canvas.contour_edges[e];
      vec2 side=row.zw-row.xy, offset=row.xy-from;
      float determinant=canvas_cross(ray,side);
      if (abs(determinant)<1e-7) continue;
      float t=canvas_cross(offset,side)/determinant;
      float u=canvas_cross(offset,ray)/determinant;
      if (t>1e-5 && t<limit && u>=0.0 && u<=1.0) return true;
    }
  }
  return false;
}
`;
