# Windows compositor quality acceptance

Run from the repository root on Windows x64 with an interactive window station, Python 3.10+, Pillow and a hardware WGL driver. Point the script at an isolated, matched directory containing the compiled public CLI and its normal native siblings. Never point outputs at `dist` or a running app. The script requires a new output directory, deletes the scratch authored projects after packaging, and uses one never-switched private desktop per run. It neither injects input nor touches any existing Run.

```powershell
# $bin: matched CLI and Player siblings; $out: new scratch directory.
python scripts/windows-quality-effects-smoke.py $bin $out
```

Optional fixed-clock diagnostics: compile each probe from the same source snapshot as the packaged Player. These are separate from the public frame and HWND evidence. Omit both flags to exercise just the installed/public binaries.

```powershell
cmake -S scripts/windows-quality-effects-probe -B "$env:TEMP/domiro-effects-sequence-probe" -G "Visual Studio 17 2022" -A x64
cmake --build "$env:TEMP/domiro-effects-sequence-probe" --config Release --target domiro-windows-quality-effects-probe --parallel 4
cmake -S scripts/windows-whale-quality -B "$env:TEMP/domiro-effects-whale-probe" -G "Visual Studio 17 2022" -A x64
cmake --build "$env:TEMP/domiro-effects-whale-probe" --config Release --target domiro-windows-whale-quality --parallel 4
python scripts/windows-quality-effects-smoke.py $bin $out `
  --effects-probe "$env:TEMP/domiro-effects-sequence-probe/Release/domiro-windows-quality-effects-probe.exe" `
  --whale-probe "$env:TEMP/domiro-effects-whale-probe/Release/domiro-windows-whale-quality.exe"
```

`--only fixture` and `--only whale` run separate suites. Per-package `commands.log` and `effective.json` record exact commands and resolved settings. The public CLI writes `app.manifest.json` using `build --project ... --output ... [--profile ...]`; its bundled Player is verified against the supplied sibling and exercised with `--check-manifest` and `--render-manifest ... --backend gpu --output ...`. `report.json` records manifests, revisions, executable digests, checks and timing. To inspect the raw authored fixture without building: `python scripts/windows-quality-effects-fixture.py <new-source-dir> [--variant <name>]`.

## Paper Lantern: isolated framework proof

An original animated paper cutout has two alpha apertures: one reveals transparent background, one an opaque receiver. Light travels obliquely across the panels, so one projected aperture is measurable away from the caster. The receiver is a pair of welded, coplanar opaque materials; the ink is generated on the shared interior edge, not painted into a texture. The packaged full settings are 4× MSAA, nearest sampling, TAA and directional shadows enabled, AgX, target 120 fps. Each image control changes one authored input except the 1× sampling diagnostic, which holds TAA off as in its 4× baseline.

- `fixture/comparison.png`: public GPU RGBA composited over identical dark/light backgrounds, with MASK, ink, shadow, view transform and TAA controls. `fixture/visual.json` records actual hole and receiver pixels, projected aperture A/B, ink-locality checks, directional-shadow centroid displacement, matched AgX alpha, fractional coverage and deterministic repeated export.
- `fixture/shadow-motion.png`: public exports of separately authored clip endpoints versus their respective no-shadow releases. Not a live sequence. With `--effects-probe`, `fixture/probe-shadow-motion.png` and `fixture/{full,no-shadow}/sequence.json` show samples from the same authored clip on a test-controlled clock. The probe verifies the renderer's pending-to-settled transition and reports coverage changes if forced to draw again after settling; pending=false does not imply every forced redraw is byte-identical.
- `fixture/{full,static,static-no-taa}/live.json` and `win-frame.tsv`: real owned layered HWND, visible style, loaded revision and clean exit; a stationary TAA scene settles and ceases paced submissions, while its no-TAA control only uploads the startup frame. `DOMIRO_WIN_FRAME_TRACE` is set only for the directly launched, CLI-exported Player because public `run` intentionally filters the child's environment. Trace times are Windows HWND API returns, not capture, screen scanout or a monitor refresh guarantee. Offline images and the fixed-clock probe are separate from the HWND proof.

## Whale: application appearance, not isolated framework proof

The unmodified `examples/whale-girl` source is copied into scratch. Default 60 and `highRefresh` 120 differ only in target cadence; `cinematic` retains 60 and adds TAA, directional shadows and AgX. `whale/comparison.png` uses public Player rest frames. `whale/probe-motion-comparison.png`, when enabled, compares the same authored motion samples over the same backgrounds; it uses existing whale probe sources and persistent render history, which need not byte-match the public cinematic one-shot. All three profiles also start and cleanly stop CLI-exported Players on private desktops. These comparisons document this app's look; they neither isolate an individual feature nor establish that cinematic is the better default.
