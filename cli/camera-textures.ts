// SPDX-License-Identifier: MIT
export type CameraTextureBinding = { readonly cameraTexture: string };
export type CameraTexture = { id: string; camera: string; width: number; height: number };

export const cameraTextureCount = 4;
export const cameraTextureExtent = 1024;
export const cameraTexturePixels = 1_048_576;
const idPattern = /^[A-Za-z0-9._:-]{1,96}$/;

function exact(raw: unknown, where: string, keys: readonly string[]): Record<string, unknown> {
  if (!raw || typeof raw !== 'object' || Array.isArray(raw) ||
      Object.keys(raw).length !== keys.length || keys.some(key => !Object.hasOwn(raw, key))) {
    throw Error(`${where}: expected {${keys.join(', ')}}`);
  }
  return raw as Record<string, unknown>;
}

function name(value: unknown, where: string): string {
  if (typeof value !== 'string' || !idPattern.test(value)) throw Error(`${where}: expected a portable ASCII identifier`);
  return value;
}

export function cameraTextureBinding(raw: unknown, where: string): CameraTextureBinding {
  return {cameraTexture: name(exact(raw, where, ['cameraTexture']).cameraTexture, where)};
}

export function compileCameraTextures(raw: unknown, cameras: readonly {id: string}[] = []): CameraTexture[] {
  if (raw === undefined) return [];
  const where = 'domiro.project.json: cameraTextures';
  if (!Array.isArray(raw) || !raw.length || raw.length > cameraTextureCount) {
    throw Error(`${where}: expected 1–${cameraTextureCount} declarations`);
  }
  const ids = new Set<string>();
  let pixels = 0;
  const extent = (value: unknown, at: string) => {
    if (typeof value !== 'number' || !Number.isInteger(value) || value < 1 || value > cameraTextureExtent) {
      throw Error(`${at}: expected 1–${cameraTextureExtent} physical pixels`);
    }
    return value;
  };
  return raw.map((value, i) => {
    const at = `${where}[${i}]`;
    const row = exact(value, at, ['id', 'camera', 'width', 'height']);
    const id = name(row.id, `${at}.id`), camera = name(row.camera, `${at}.camera`);
    if (ids.has(id)) throw Error(`${at}: duplicate camera texture ID ${id}`);
    if (!cameras.some(row => row.id === camera)) throw Error(`${at}: unknown named camera ${camera}`);
    ids.add(id);
    const width = extent(row.width, `${at}.width`), height = extent(row.height, `${at}.height`);
    pixels += width * height;
    if (pixels > cameraTexturePixels) throw Error(`${where}: total camera texture pixel budget exceeded`);
    return {id, camera, width, height};
  });
}
