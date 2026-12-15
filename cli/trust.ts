import fs from 'node:fs';
import os from 'node:os';
import { isAbsolute } from 'node:path';
import { windowsTrust } from './windows-trust';

let windowsProfile: string | undefined;
export function currentUserProfile(): string {
  const windows = process.platform === 'win32';
  if (windows && windowsProfile) return windowsProfile;
  const path = windows ? windowsTrust({ action: 'profile' }) : os.userInfo().homedir;
  if (!isAbsolute(path) || (windows && !/^[a-z]:\\/i.test(path))) throw Error('Cannot locate the current user profile');
  const canonical = fs.realpathSync.native(path);
  if (windows) windowsProfile = canonical;
  return canonical;
}
