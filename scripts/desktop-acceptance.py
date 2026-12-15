"""Run on a real interactive desktop. Captures explicit observations, never infers visual success.
Usage: python scripts/desktop-acceptance.py --backend x11 --report host-x11.json
"""
import argparse
import json
import os
import platform
import sys
from datetime import datetime, timezone
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--backend', choices=('windows', 'x11', 'wayland'), required=True)
    parser.add_argument('--report', required=True, type=Path)
    args = parser.parse_args()
    if args.report.exists():
        parser.error('choose a new report path')
    session = os.environ.get('XDG_SESSION_TYPE', '').lower()
    if args.backend == 'windows' and os.name != 'nt' or args.backend != 'windows' and (sys.platform != 'linux' or session != args.backend):
        parser.error('current operating system/session does not match requested backend')
    if not sys.stdin.isatty():
        parser.error('manual acceptance requires an interactive terminal')
    print('Use the same project and Domiro revision in each real desktop session. No fabricated/virtual-session passes.')
    report = {'backend':args.backend,'os':platform.platform(),'desktop':os.environ.get('XDG_CURRENT_DESKTOP'),'timeUTC':datetime.now(timezone.utc).isoformat(),'results':{}}
    for field in ('Domiro build/revision', 'Project asset revision', 'Display scaling, monitors and GPU/driver', 'Shell/compositor and version'):
        value=input(field+': ').strip()
        if not value: parser.error('environment and revision evidence are required')
        report[field]=value
    cases = {
        'W01':'Switch the same project from windowed to fullscreen. Drag an interactive object inside the unchanged world; check window origin and noninteractive objects.',
        'W02':'Put a text editor behind the overlay. Click transparent parts and opaque interactive parts. Drag out of shape, cancel capture, verify focus belongs to the expected app.',
        'W03':'Attach a wallpaper behind desktop icons. Select and drag an icon, then restart desktop shell if safe. Observe actual layer and Run identity; do not mark an ordinary window successful.',
        'W04':'Compare two independent Runs with one Run owning two surfaces. Obscure the wallpaper, keep foreground UI usable; check pause only the occluded surface.',
        'W05':'Move between monitors of different scale. Check projection/hit coordinates, disconnect a display and check recovery.',
        'IME':'Compose Chinese using the OS IME, confirm candidate with Enter, then explicitly submit once. Incoming content and panel motion must preserve caret and drafts.'}
    for key, description in cases.items():
        print('\n'+key+': '+description)
        result=input('pass/fail/blocked: ').strip().lower()
        if result not in ('pass','fail','blocked'): parser.error('explicit result required for '+key)
        notes=input('Observed result / evidence or precise blocker: ').strip()
        if not notes: parser.error('evidence required for '+key)
        report['results'][key]={'result':result,'observation':notes}
    with args.report.open('x',encoding='utf8') as out: json.dump(report,out,ensure_ascii=False,indent=2)
    return 0 if all(r['result']=='pass' for r in report['results'].values()) else 1

if __name__=='__main__': sys.exit(main())
