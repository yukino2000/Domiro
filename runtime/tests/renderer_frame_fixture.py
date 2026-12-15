# SPDX-License-Identifier: MIT
"""Export the Windows R05 two-light fixture for renderer_frame_cost; no player is launched."""
import argparse
from pathlib import Path
import sys

sys.dont_write_bytecode = True
from rendered_frame_acceptance import ROOT, make_package


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('work', type=Path, help='directory in which to create a new two-light package')
    parser.add_argument('--cli', type=Path, default=ROOT / 'dist/domiro.exe')
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    lights = [
        {'id': 'key', 'type': 'directional', 'direction': [0, 0, 1], 'intensity': .5},
        {'id': 'fill', 'type': 'directional', 'direction': [1, 0, 0], 'intensity': .5},
    ]
    package = make_package(args.cli.resolve(strict=True), args.work.resolve(), 'two-light', lights)
    print(package / 'scene.render')


if __name__ == '__main__':
    main()
