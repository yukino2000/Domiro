import { invalid, type Face, type Mesh, type Vec3, type Vertex } from './mesh-edit';

const minus = (a: Vec3, b: Vec3): Vec3 => [a[0]-b[0], a[1]-b[1], a[2]-b[2]];
const dot = (a: Vec3, b: Vec3) => a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
const cross = (a: Vec3, b: Vec3): Vec3 => [a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]];
function unit(v: Vec3): Vec3 {
  const length = Math.hypot(...v);
  if (!length || !Number.isFinite(length)) invalid('mesh.shade_by_angle', 'undefined normal');
  return [v[0]/length, v[1]/length, v[2]/length];
}

// Bake a corner normal, not a vertex position. A fan can cross a UV seam but not a
// non-manifold edge, reversed face, vertex-only contact or the selection boundary.
export function shadeByAngle(mesh: Mesh, vertices: ReadonlyMap<string, Vertex>, selected: ReadonlyMap<string, Face>, degrees: number): Mesh {
  const parent: number[] = [], weighted: Vec3[] = [];
  const offsets = new Map<string, number>();
  type Side = { start: string; from: number; to: number; normal: Vec3 };
  // null = non-manifold or unselected side. No dependence on the order of selection.
  const sides = new Map<string, Side[] | null>();
  for (const f of mesh.faces) {
    const active = selected.has(f.id), n = f.corners.length;
    const rows = active ? f.corners.map(c => vertices.get(c.vertex)!.position) : [];
    const offset = parent.length;
    let normal: Vec3 = [0,0,0];
    if (active) {
      // ReadMesh already validates simple planar faces. Translate and scale first
      // to avoid losing narrow triangles or underflowing normals on tiny models.
      const relative = rows.map(p=>minus(p,rows[0]));
      const size = relative.reduce((s,p)=>Math.max(s,Math.abs(p[0]),Math.abs(p[1]),Math.abs(p[2])),0);
      for (const p of relative) for (const k of [0,1,2]) p[k] /= size;
      for (let i=1; i+1<n; ++i) {
        const term = cross(relative[i],relative[i+1]);
        for (let k=0;k<3;++k) normal[k] += term[k];
      }
      normal = unit(normal);
      offsets.set(f.id, offset);
      for (let i=0; i<n; ++i) {
        const a=unit(minus(relative[(i+n-1)%n],relative[i])), b=unit(minus(relative[(i+1)%n],relative[i]));
        const c=cross(b,a); let angle=Math.atan2(Math.hypot(...c),dot(a,b));
        if (dot(c,normal)<0) angle=2*Math.PI-angle; // reflex corner of an n-gon
        weighted.push([normal[0]*angle,normal[1]*angle,normal[2]*angle]);
        parent.push(offset+i);
      }
    }
    for (let i=0; i<n; ++i) {
      const j=(i+1)%n, a=f.corners[i].vertex, b=f.corners[j].vertex;
      const key=JSON.stringify(a<b?[a,b]:[b,a]);
      const pair=sides.get(key);
      if (!active || pair===null || pair?.length===2) sides.set(key,null);
      else {
        const side={start:a,from:offset+i,to:offset+j,normal};
        if (pair) pair.push(side); else sides.set(key,[side]);
      }
    }
  }
  function root(i:number):number {
    while(parent[i]!==i){parent[i]=parent[parent[i]];i=parent[i];} return i;
  }
  const threshold=Math.cos(degrees*Math.PI/180);
  for (const pair of sides.values()) {
    if (!pair || pair.length!==2) continue;
    const [a,b]=pair, cosine=dot(a.normal,b.normal);
    if (a.start===b.start || cosine+1e-12<threshold || cosine<=-1+1e-12) continue;
    parent[root(a.from)]=root(b.to); parent[root(a.to)]=root(b.from);
  }
  const sums=new Map<number,Vec3>();
  for (let i=0; i<parent.length; ++i) {
    const r=root(i), sum=sums.get(r);
    if (!sum) sums.set(r,[...weighted[i]]);
    else for(let k=0;k<3;++k) sum[k]+=weighted[i][k];
  }
  for (const [i,sum] of sums) sums.set(i,unit(sum));
  return {...mesh,faces:mesh.faces.map(f=>{
    const start=offsets.get(f.id); if(start===undefined) return f;
    return {...f,corners:f.corners.map((c,i)=>({...c,normal:sums.get(root(start+i))!}))};
  })};
}
