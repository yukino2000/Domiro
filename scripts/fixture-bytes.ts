// SPDX-License-Identifier: MIT
import { encodeMesh } from '../cli/mesh-codec';

/** Smoke projects share the source codec with init and glTF import. */
export function fixtureBytes(value: unknown): Buffer | string {
  if (value && typeof value === 'object' && 'format' in value && value.format === 'domiro.mesh/1') {
    return encodeMesh(value);
  }
  return JSON.stringify(value);
}
