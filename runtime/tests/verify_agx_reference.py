#!/usr/bin/env python3
"""Compare real OpenGL output against the official Blender v4.2.1 OCIO reference."""
import argparse
import hashlib
from pathlib import Path
import subprocess

from generate_agx_lut import CONFIG_SHA256, LUT_SHA256, ADAPT_SHA256, np, ocio, processor


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("config", type=Path)
    args.add_argument("test_exe", type=Path, help="CMake target domiro-gl-agx-test")
    opts = args.parse_args()
    for path, expected in ((opts.config, CONFIG_SHA256),
                           (opts.config.parent / "luts/AgX_Base_sRGB.cube", LUT_SHA256),
                           (opts.config.parent / "luts/xyz_E_to_D65.spimtx", ADAPT_SHA256)):
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            args.error(f"not the official Blender v4.2.1 input: {path}")
    cpu = processor(ocio.Config.CreateFromFile(str(opts.config.resolve())))
    command = [str(opts.test_exe.resolve()), "OFF", "--reference-grid"]
    run = subprocess.run(command, check=True, stdout=subprocess.PIPE, text=True)
    groups = {}
    for row in run.stdout.splitlines():
        if not row.startswith("sample,"):
            print(row)
            continue
        _, samples, taa, _, *data = row.split(",")
        groups.setdefault((samples, taa), []).append([float(x) for x in data])
    if {taa for samples, taa in groups if samples == "1"} != {"0", "1"} or not all(
            any(s != "1" and t == taa for s, t in groups) for taa in ("0", "1")):
        raise SystemExit("missing 1x/MSAA coverage with and without TAA")
    for (samples, taa), data in groups.items():
        rgb = np.array([row[:3] for row in data], dtype=np.float32)
        expected_alpha = np.floor(np.array([row[3] for row in data]) * 255 + .5)
        observed = np.array([row[4:] for row in data])
        cpu.applyRGB(rgb)
        expected_rgb = np.floor(np.clip(rgb, 0, 1) * 255 + .5)
        expected_rgb[expected_alpha == 0] = 0
        error = np.abs(expected_rgb - observed[:, :3])
        alpha_error = np.abs(expected_alpha - observed[:, 3])
        print(f"{samples}x TAA={taa}: n={len(data)} RGB max={error.max():.0f}, "
              f"MAE={error.mean():.3f}, RMS={np.sqrt(np.mean(error ** 2)):.3f}, "
              f"alpha max={alpha_error.max():.0f}, MAE={alpha_error.mean():.3f} (8-bit codes)")
        if error.max() > 3 or alpha_error.max() > 1:
            raise SystemExit("OpenGL / Blender reference error exceeded threshold")


if __name__ == "__main__":
    main()
