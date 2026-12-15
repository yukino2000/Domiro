# T13/B05: independently verify the export ledger before inspecting or running this fixture.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Inspect','Observe')][string]$Mode,
    [Parameter(Mandatory)][ValidateSet('static','script','native')][string]$Kind,
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-fA-F]{64}$')][string]$LedgerSha256,
    [switch]$DeveloperPreflight
)
$ErrorActionPreference = 'Stop'
if (-not [Environment]::Is64BitProcess -or $env:PROCESSOR_ARCHITECTURE -ne 'AMD64') { throw 'Use native Windows x64 PowerShell' }
if ($DeveloperPreflight -and $Mode -eq 'Observe') { throw 'Observe requires the existing disposable consumer guest' }
if (-not $DeveloperPreflight) {
    $principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Use a non-admin guest account' }
    foreach ($tool in @('domiro','cl','gcc','clang','zig','cmake','cargo','rustc','bun','node','npm','python','py')) {
        if (Get-Command $tool -ErrorAction SilentlyContinue) { throw "Clean guest has $tool on PATH (including Store aliases)" }
    }
    $active = @(Get-NetAdapter | Where-Object Status -eq 'Up')
    if ($active.Count -ne 0) { throw 'Disconnect guest network adapters first' }
}
foreach ($dll in @('MSVCP140.dll','MSVCP140_2.dll','VCRUNTIME140.dll','VCRUNTIME140_1.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path "$env:SystemRoot\System32" $dll) -PathType Leaf)) {
        throw "Missing guest runtime $dll; use a guest with the official x64 VC++ Redistributable provided"
    }
}
function Hash([string]$File) { (Get-FileHash -Algorithm SHA256 -LiteralPath $File).Hash.ToLowerInvariant() }
function Plain($Item) {
    if ($Item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Reparse point: $($Item.FullName)" }
}
$ledger = Get-Item -LiteralPath (Join-Path $PSScriptRoot "$Kind.sha256.json")
Plain $ledger
if ($ledger.PSIsContainer -or $ledger.Length -gt 16384 -or (Hash $ledger.FullName) -ne $LedgerSha256.ToLowerInvariant()) {
    throw 'Ledger does not match the independently supplied SHA-256'
}
$folder = Get-Item -LiteralPath (Join-Path $PSScriptRoot $Kind)
Plain $folder
if (-not $folder.PSIsContainer) { throw 'Expected a package directory' }
$app = $folder.FullName
$manifest = Join-Path $app 'app.manifest.json'
$player = Join-Path $app 'domiro-player.exe'
$base = @('app.manifest.json','scene.tri','LICENSE','nlohmann-json.LICENSE','domiro-player.exe','domiro-host.exe')
# Older frozen tarballs copied the authoring renderer.
$optional = @('domiro-render.exe','startup-settings.cmd','runtime-THIRD_PARTY_NOTICES','ui-layout-THIRD_PARTY_NOTICES','ui-panel-THIRD_PARTY_NOTICES')
$extra = switch ($Kind) {
    'script' { 'behavior.source.json','domiro-behavior-runtime.dll','QuickJS-ng.LICENSE','QuickJS-ng.ORIGIN' }
    'native' { 'native-frame-0.dll' }
    default { @() }
}
$required = $base + @($extra)
$entries = @(Get-ChildItem -LiteralPath $app -Force)
$hashes = (Get-Content -LiteralPath $ledger.FullName -Raw | ConvertFrom-Json).PSObject.Properties
if ($entries.Count -ne @($hashes).Count) { throw 'Ledger and package inventories differ' }
foreach ($name in $required) {
    if ($entries.Name -cnotcontains $name) { throw "Missing required $name" }
}
foreach ($entry in $entries) {
    Plain $entry
    $expected = @($hashes | Where-Object Name -CEQ $entry.Name)
    if ($entry.PSIsContainer -or ($required + $optional) -cnotcontains $entry.Name -or $expected.Count -ne 1 -or
        $expected[0].Value -cnotmatch '^[0-9a-f]{64}$' -or (Hash $entry.FullName) -cne $expected[0].Value) { throw "Unexpected or changed payload: $($entry.Name)" }
}
$doc = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
if ($doc.projectId -cne "clean.behavior.$Kind" -or $doc.format -cne 'domiro.app/1' -or
    ($null -ne $doc.behavior) -ne ($Kind -eq 'script') -or ($null -ne $doc.nativeFrame) -ne ($Kind -eq 'native')) {
    throw 'Not the expected fixture'
}
if ($Kind -eq 'script' -and ($doc.behavior.source -cne 'behavior.source.json' -or
    (Hash (Join-Path $app 'behavior.source.json')) -cne $doc.behavior.sha256 -or
    (Hash (Join-Path $app 'domiro-behavior-runtime.dll')) -cne $doc.behavior.componentSha256)) { throw 'Bad script digest closure' }
if ($Kind -eq 'native' -and (@($doc.nativeFrame.modules).Count -ne 1 -or
    $doc.nativeFrame.modules[0].library -cne 'native-frame-0.dll' -or
    (Hash (Join-Path $app 'native-frame-0.dll')) -cne $doc.nativeFrame.modules[0].sha256)) { throw 'Bad native digest closure' }

function Begin-Player([string]$Option, [bool]$Capture) {
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = $player
    $start.Arguments = "$Option `"$manifest`""
    $start.WorkingDirectory = $app
    $start.UseShellExecute = $false
    $start.RedirectStandardError = $Capture
    $start.RedirectStandardOutput = $Capture
    $start.CreateNoWindow = $Capture
    [Diagnostics.Process]::Start($start)
}
function Invoke-Player([string]$Option) {
    $proc = Begin-Player $Option $true
    try {
        $stdout = $proc.StandardOutput.ReadToEndAsync()
        $stderr = $proc.StandardError.ReadToEndAsync()
        if (-not $proc.WaitForExit(8000)) { $proc.Kill(); throw "Player timed out: $Option" }
        @{ Exit = $proc.ExitCode; Out = $stdout.GetAwaiter().GetResult(); Err = $stderr.GetAwaiter().GetResult() }
    } finally { $proc.Dispose() }
}
$inspect = Invoke-Player '--check-manifest'
if ($inspect.Exit -ne 0) { throw "Packaged runtime could not validate: $($inspect.Err)" }
$cap = $inspect.Out | ConvertFrom-Json
if ($cap.format -cne 'domiro.player-check/1' -or $cap.standaloneRegistration -ne 1) { throw 'Stale packaged player' }
if ($Mode -eq 'Inspect') {
    Write-Output "Hash closure and runtime preflight passed ($Kind); no application code executed."
    return
}
$registry = Join-Path ([Environment]::GetFolderPath('UserProfile')) '.domiro-runs'
function Records { Get-ChildItem -LiteralPath $registry -Filter '*.json' -File -ErrorAction SilentlyContinue }
if (-not $DeveloperPreflight -and @(Records).Count) { throw 'Stop all other Domiro runs first' }
function Request([string]$RunId, [string]$Method) {
    $pipe = [IO.Pipes.NamedPipeClientStream]::new('.', "domiro-$RunId", [IO.Pipes.PipeDirection]::InOut, [IO.Pipes.PipeOptions]::Asynchronous)
    try {
        $pipe.Connect(2000)
        $bytes = [Text.Encoding]::UTF8.GetBytes((@{id=1; runId=$RunId; method=$Method; params=@{}} | ConvertTo-Json -Compress) + "`n")
        $send = $pipe.WriteAsync($bytes, 0, $bytes.Length)
        if (-not $send.Wait(2500)) { throw 'Run pipe write timed out' }
        $reader = [IO.StreamReader]::new($pipe)
        $line = $reader.ReadLineAsync()
        if (-not $line.Wait(2500)) { throw 'Run pipe reply timed out' }
        $reply = $line.GetAwaiter().GetResult() | ConvertFrom-Json
        if ($reply.id -ne 1 -or $null -eq $reply.result) { throw "Run RPC failed: $Method" }
        $reply.result
    } finally { $pipe.Dispose() }
}
$child = Begin-Player '--standalone' $false
try {
    $deadline = [Diagnostics.Stopwatch]::StartNew()
    do {
        if ($child.HasExited) { throw "Packaged player exited early: $($child.ExitCode)" }
        $record = @(Records)
        if ($record.Count -eq 1) { break }
        Start-Sleep -Milliseconds 30
    } while ($deadline.ElapsedMilliseconds -lt 8000)
    if ($record.Count -ne 1) { throw 'Standalone Run registration missing' }
    $row = Get-Content -LiteralPath $record[0].FullName -Raw | ConvertFrom-Json
    if ($row.projectId -cne $doc.projectId -or $row.runId -cnotmatch '^[0-9a-f-]{36}$' -or $record[0].BaseName -cne $row.runId) { throw 'Wrong Run record' }
    $live = Request $row.runId 'runs.status'
    if ($live.kind -ne 'desktop' -or $live.state -ne 'ready' -or $live.runId -ne $row.runId) { throw 'Wrong Run status' }
    # The interactive observer compares actual desktop pixels; no Python, SDK or compiler on guest.
    Start-Sleep -Seconds 4
    if ((Request $row.runId 'runs.stop').state -ne 'stopping' -or -not $child.WaitForExit(8000) -or
        $child.ExitCode -ne 0 -or (Test-Path -LiteralPath $record[0].FullName)) { throw 'Standalone Run did not stop and unregister' }
    Write-Output "Registered, ready, stopped and unregistered ($Kind). Record visual evidence separately."
} finally {
    if (-not $child.HasExited) { $child.Kill(); [void]$child.WaitForExit(3000) }
    $child.Dispose()
}
