import { spawnSync } from 'node:child_process';
import { lstatSync, realpathSync } from 'node:fs';
import { dirname, join } from 'node:path';
import windowsTrustSource from './windows-trust.cs' with { type: 'text' };

// Code and data are distinct stdin lines, not PowerShell expressions or arguments.
// Use a private compiler directory, never the author's TEMP, profile, or cwd.
const script = String.raw`
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$workspace = $null
try {
  $code = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String([Console]::In.ReadLine()))
  # Shell folders can expand an inherited USERPROFILE even with a replacement env.
  # Anchor the compiler workspace to the token's registered local profile instead.
  $sid = [Security.Principal.WindowsIdentity]::GetCurrent().User
  $profileKey = 'HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows NT\CurrentVersion\ProfileList\' + $sid.Value
  $profileRoot = [Microsoft.Win32.Registry]::GetValue($profileKey, 'ProfileImagePath', $null)
  if ($profileRoot -notmatch '^[a-zA-Z]:\\') { throw 'No local user profile' }
  $folder = [IO.Path]::Combine($profileRoot, 'AppData', 'Local')
  if ($folder -notmatch '^[a-zA-Z]:\\' -or -not [IO.Directory]::Exists($folder)) { throw 'No local application data folder' }
  for ($directory = [IO.DirectoryInfo]::new($folder); $directory -ne $null; $directory = $directory.Parent) {
    if ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Reparse point in compiler path' }
  }
  $security = [Security.AccessControl.DirectorySecurity]::new()
  $parentSecurity = [IO.Directory]::GetAccessControl($folder)
  $trustedSids = @($sid.Value, 'S-1-5-18', 'S-1-5-32-544')
  if ($parentSecurity.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $trustedSids) { throw 'Untrusted compiler parent owner' }
  foreach ($entry in $parentSecurity.GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier])) {
    # Write data/attributes, delete (including children), write ACL, or change owner.
    if ($entry.AccessControlType -eq 'Allow' -and ($entry.FileSystemRights -band 0xD0156) -and $entry.IdentityReference.Value -notin $trustedSids) {
      throw 'Writable compiler parent'
    }
  }
  $security.SetOwner($sid)
  $security.SetAccessRuleProtection($true, $false)
  $rule = [Security.AccessControl.FileSystemAccessRule]::new($sid, 'FullControl', 'ContainerInherit,ObjectInherit', 'None', 'Allow')
  $security.AddAccessRule($rule)
  $workspace = [IO.Path]::Combine($folder, 'domiro-trust-' + [Guid]::NewGuid().ToString('N'))
  [void][IO.Directory]::CreateDirectory($workspace, $security)
  $env:TMP = $workspace
  $env:TEMP = $workspace
  Add-Type -TypeDefinition $code -Language CSharp
  [IO.Directory]::Delete($workspace, $true)
  $workspace = $null
  $req = ConvertFrom-Json ([Text.Encoding]::UTF8.GetString([Convert]::FromBase64String([Console]::In.ReadLine())))
  $result = [DomiroWindowsTrust]::Execute($req.action, $req.run, $req.record, $req.ticket, $req.token, $req.grant)
  [Console]::Write($result)
} catch {
  # Never surface exceptions carrying user paths, registry records, or bearer data.
  exit 1
} finally {
  if ($workspace -ne $null) { [IO.Directory]::Delete($workspace, $true) }
}
`;
const encodedScript = Buffer.from(script, 'utf16le').toString('base64');
const encodedSource = Buffer.from(windowsTrustSource, 'utf8').toString('base64');

type Request = { action: 'profile' }
  | { action: 'check' | 'read'; ticket: string }
  | { action: 'revoke'; run: string; record: string }
  | { action: 'grant'; run: string; record: string; ticket: string; token: string; grant: string };

export function windowsTrust(request: Request): string {
  // The native launcher sets this via GetSystemDirectoryW and overwrites any
  // inherited value. Direct source developers must supply their OS directory.
  const supplied = process.env.DOMIRO_SYSTEM_DIRECTORY;
  if (!supplied || !/^[a-z]:[\\/]/i.test(supplied)) {
    throw Error('Windows trust requires the Domiro launcher or an explicit DOMIRO_SYSTEM_DIRECTORY');
  }
  const system = realpathSync.native(supplied);
  const shell = join(system, 'WindowsPowerShell', 'v1.0', 'powershell.exe');
  if (!lstatSync(shell, { throwIfNoEntry: false })?.isFile() || realpathSync.native(shell).toLowerCase() !== shell.toLowerCase()) {
    throw Error('Cannot locate the Windows PowerShell system executable');
  }
  const root = dirname(system);
  const input = `${encodedSource}\n${Buffer.from(JSON.stringify(request), 'utf8').toString('base64')}\n`;
  const result = spawnSync(shell, ['-NoLogo', '-NoProfile', '-NonInteractive', '-EncodedCommand', encodedScript], {
    cwd: system, env: { SystemRoot: root, WINDIR: root, PATH: system, PSModulePath: join(dirname(shell), 'Modules') },
    input, encoding: 'utf8', timeout: 30_000, maxBuffer: 256 * 1024, windowsHide: true,
  });
  if (result.error || result.status !== 0) throw Error('Windows private file validation or update failed');
  return result.stdout;
}
