export type Vec2 = [number, number];
export type Vec3 = [number, number, number];
export type TriangleIndices = [number, number, number];

// Predicates run in face-local coordinates scaled to a span of roughly one.
const epsilon = 1e-12;
const planarTolerance = 1e-10;
const subtract = (a: Vec3, b: Vec3): Vec3 => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
const cross = (a: Vec3, b: Vec3): Vec3 => [
  a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0],
];
const dot = (a: Vec3, b: Vec3): number => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
const maxAbs = ([x, y, z]: Vec3): number => Math.max(Math.abs(x), Math.abs(y), Math.abs(z));
const divide = ([x, y, z]: Vec3, scale: number): Vec3 => [x / scale, y / scale, z / scale];
const orient = (a: Vec2, b: Vec2, c: Vec2): number =>
  (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
const sign = (n: number): number => n > epsilon ? 1 : n < -epsilon ? -1 : 0;

function overlaps(a: Vec2, b: Vec2, c: Vec2, d: Vec2): boolean {
  if (Math.max(a[0], b[0]) + epsilon < Math.min(c[0], d[0]) ||
      Math.max(c[0], d[0]) + epsilon < Math.min(a[0], b[0]) ||
      Math.max(a[1], b[1]) + epsilon < Math.min(c[1], d[1]) ||
      Math.max(c[1], d[1]) + epsilon < Math.min(a[1], b[1])) return false;
  return sign(orient(a, b, c)) * sign(orient(a, b, d)) <= 0 &&
    sign(orient(c, d, a)) * sign(orient(c, d, b)) <= 0;
}

function project(points: readonly Vec3[], reject: (reason: string) => never): Vec2[] {
  let relative = points.map(point => subtract(point, points[0]));
  let scale = relative.reduce((largest, point) => Math.max(largest, maxAbs(point)), 0);
  // Subtracting opposite-sign finite extremes can overflow. Rescale first in that case.
  if (!Number.isFinite(scale)) {
    scale = points.reduce((largest, point) => Math.max(largest, maxAbs(point)), 0);
    const origin = divide(points[0], scale);
    relative = points.map(point => subtract(divide(point, scale), origin));
    scale = relative.reduce((largest, point) => Math.max(largest, maxAbs(point)), 0);
  }
  if (scale === 0) reject('face has coincident corners');
  relative = relative.map(point => divide(point, scale));

  // Find a non-collinear basis even when the first corners are collinear or the
  // polygon's total area cancels out (for example, a self-intersecting polygon).
  let axis = relative[0];
  let axisLength = 0;
  for (const point of relative) {
    const length = dot(point, point);
    if (length > axisLength) { axis = point; axisLength = length; }
  }
  let normal: Vec3 = [0, 0, 0];
  let normalLength = 0;
  for (const point of relative) {
    const candidate = cross(axis, point);
    const length = dot(candidate, candidate);
    if (length > normalLength) { normal = candidate; normalLength = length; }
  }
  if (normalLength <= epsilon * epsilon) reject('face is degenerate (collinear or too thin)');
  normal = divide(normal, Math.sqrt(normalLength));
  for (const point of relative) {
    if (Math.abs(dot(normal, point)) > planarTolerance) reject('face is not planar');
  }

  const [x, y, z] = normal.map(Math.abs);
  if (x >= y && x >= z) return relative.map(point => [point[1], point[2]]);
  if (y >= z) return relative.map(point => [point[2], point[0]]);
  return relative.map(point => [point[0], point[1]]);
}

/** Triangulate a simple planar polygon, retaining winding and source corner indices. */
export function triangulate(points: readonly Vec3[], reject: (reason: string) => never): TriangleIndices[] {
  const shape = project(points, reject);
  const n = shape.length;
  let area = 0;
  for (let i = 0; i < n; i++) {
    const previous = shape[(i + n - 1) % n];
    const a = shape[i];
    const b = shape[(i + 1) % n];
    area += orient(shape[0], a, b);
    for (let j = i + 1; j < n; j++) {
      const c = shape[j];
      if (Math.abs(a[0] - c[0]) <= epsilon && Math.abs(a[1] - c[1]) <= epsilon) {
        reject('face has coincident corners');
      }
      // Neighboring edges share an endpoint; their overlap is checked separately.
      if (j === i + 1 || (i === 0 && j === n - 1)) continue;
      if (overlaps(a, b, c, shape[(j + 1) % n])) reject('face has intersecting edges');
    }
    if (sign(orient(previous, a, b)) === 0 &&
        (previous[0] - a[0]) * (b[0] - a[0]) + (previous[1] - a[1]) * (b[1] - a[1]) > 0) {
      reject('face has overlapping adjacent edges');
    }
  }
  const winding = sign(area);
  if (winding === 0) reject('face has zero projected area');

  const remaining = shape.map((_, i) => i);
  const triangles: TriangleIndices[] = [];
  while (remaining.length > 3) {
    let clipped = false;
    for (let k = 0; k < remaining.length; k++) {
      const i = remaining[(k + remaining.length - 1) % remaining.length];
      const j = remaining[k];
      const l = remaining[(k + 1) % remaining.length];
      const a = shape[i];
      const b = shape[j];
      const c = shape[l];
      if (winding * orient(a, b, c) <= epsilon) continue;
      // Include the boundary: a diagonal through another corner must not clip
      // that corner away, since it can carry a distinct UV.
      if (remaining.some(m => m !== i && m !== j && m !== l &&
          winding * orient(a, b, shape[m]) >= -epsilon &&
          winding * orient(b, c, shape[m]) >= -epsilon &&
          winding * orient(c, a, shape[m]) >= -epsilon)) continue;
      triangles.push([i, j, l]);
      remaining.splice(k, 1);
      clipped = true;
      break;
    }
    if (!clipped) reject('face cannot be triangulated without degenerate triangles');
  }
  const [a, b, c] = remaining;
  if (winding * orient(shape[a], shape[b], shape[c]) <= epsilon) reject('face leaves a degenerate triangle');
  triangles.push([a, b, c]);
  return triangles;
}
