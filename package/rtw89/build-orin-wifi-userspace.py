#!/usr/bin/env python3
"""Stage Realtek RTL8852BE firmware + signed unixnu-wpa_supplicant (en1) for Orin macOS 27.3 addon.

Outputs under <output>:
  - firmware/rtw89/rtw8852b_fw-1.bin (from --firmware dir, uncompressed from /lib/firmware/rtw89/rtw8852b_fw-1.bin.zst)
  - bin/unixnu-wpa_supplicant (ad-hoc signed, --pagesize 16384, org.unixnu.wifi.supplicant)
  - etc/wifi/wpa_supplicant.conf
  - Library/LaunchDaemons/org.unixnu.wifi.supplicant.plist (invokes -Dsheng -ien1)
  - report.json (includes exact CDHash for trustcache append)
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys

MODULE = Path(__file__).resolve().parent


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def check_inputs():
    req = [
        MODULE / 'tools/build-supplicant.py',
        MODULE / 'tools/prepare-supplicant.py',
        MODULE / 'userspace/driver_sheng.c',
        MODULE / 'userspace/nw_control_client.c',
        MODULE / 'userspace/nw_supplicant_frontend.c',
        MODULE / 'userspace/supplicant.config',
    ]
    missing = [str(p) for p in req if not p.is_file()]
    if missing:
        raise SystemExit('Missing Orin Wi-Fi userspace inputs: ' + ', '.join(missing))
    print(f'Orin Wi-Fi userspace inputs PASS ({len(req)} files)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', nargs='?', type=Path, help='Output staging directory')
    parser.add_argument('--firmware', type=Path, required=False,
                        help='Directory containing uncompressed rtw8852b_fw-1.bin')
    parser.add_argument('--page-size', choices=('4096', '16384'),
                        default=os.environ.get('UNIXNU_PAGE_SIZE', '16384'))
    parser.add_argument('--check-inputs', action='store_true')
    args = parser.parse_args()

    if args.check_inputs:
        check_inputs()
        return

    if not args.output or not args.firmware:
        parser.error('output and --firmware are required unless --check-inputs is set')

    fw_primary = args.firmware / 'rtw8852b_fw-1.bin'
    if not fw_primary.is_file() or fw_primary.stat().st_size < 65536:
        raise SystemExit(f'Missing or truncated rtw8852b_fw-1.bin at {fw_primary}')
    if fw_primary.read_bytes()[0] != 0xff:
        raise SystemExit(f'{fw_primary} does not start with RTW89_MFW_SIG (0xff)')

    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    for sub in ('bin', 'etc/wifi', 'Library/LaunchDaemons', 'firmware/rtw89'):
        (out / sub).mkdir(parents=True, exist_ok=True)

    shutil.copy2(fw_primary, out / 'firmware/rtw89/rtw8852b_fw-1.bin')
    fw_fallback = args.firmware / 'rtw8852b_fw.bin'
    if fw_fallback.is_file() and fw_fallback.stat().st_size >= 65536:
        shutil.copy2(fw_fallback, out / 'firmware/rtw89/rtw8852b_fw.bin')

    join = os.environ.get('UNIXNU_WIFI_JOIN')
    if join:
        shutil.copy2(Path(join), out / 'firmware/rtw89/join.txt')

    subprocess.run([sys.executable, str(MODULE / 'tools/build-supplicant.py'), '--target', 'macos'], check=True)
    binary = out / 'bin/unixnu-wpa_supplicant'
    shutil.copy2(MODULE / 'out/wpa-macos/bin/wpa_supplicant', binary)
    binary.chmod(0o755)

    entitlements = out / 'entitlements.plist'
    entitlements.write_bytes(plistlib.dumps({}))
    subprocess.run([
        'codesign', '--force', '--sign', '-', '--pagesize', args.page_size,
        '--identifier', 'org.unixnu.wifi.supplicant',
        '--entitlements', str(entitlements), str(binary),
    ], check=True)
    subprocess.run(['codesign', '--verify', '--strict', str(binary)], check=True)
    detail = subprocess.run(['codesign', '--display', '--verbose=4', str(binary)],
                            check=True, capture_output=True, text=True).stderr
    match = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
    if not match:
        raise SystemExit('signed supplicant has no CDHash')

    (out / 'etc/wifi/wpa_supplicant.conf').write_text(
        '# Networks arrive from the native Wi-Fi control channel (org.unixnu.wifi.control).\n'
        'ap_scan=1\n'
    )
    job = {
        'Label': 'org.unixnu.wifi.supplicant',
        'ProgramArguments': [
            '/private/var/ngpu/bin/unixnu-wpa_supplicant',
            '-Dsheng',
            '-ien1',
            '-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf',
            '-t',
        ],
        'RunAtLoad': True,
        'KeepAlive': True,
        'ThrottleInterval': 3,
        'UserName': 'root',
        'Umask': 0o77,
        'ProcessType': 'Interactive',
        'StandardOutPath': '/private/var/ngpu/log/wifi-supplicant.log',
        'StandardErrorPath': '/private/var/ngpu/log/wifi-supplicant.log',
    }
    (out / 'Library/LaunchDaemons/org.unixnu.wifi.supplicant.plist').write_bytes(plistlib.dumps(job))

    files = [
        p for sub in ('bin', 'etc/wifi', 'Library/LaunchDaemons', 'firmware/rtw89')
        for p in sorted((out / sub).rglob('*')) if p.is_file()
    ]
    report = {
        'built': True,
        'target': 'macos27',
        'interface': 'en1',
        'cdhash': match[1],
        'firmware_prefix': 'firmware/rtw89',
        'daemons_prefix': 'Library/LaunchDaemons',
        'files': {str(p.relative_to(out)): sha256_file(p) for p in files},
    }
    (out / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'staged Orin Wi-Fi userspace + firmware: {out}; CDHash {match[1]}')


if __name__ == '__main__':
    main()
