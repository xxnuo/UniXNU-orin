#!/usr/bin/env python3
"""Thin wrapper invoking sibling UniXNU-tegra234-nvme/scripts/build-tegra-nvme-storage.py."""
import os
from pathlib import Path
import subprocess
import sys


def find_nvme_script(tree, device):
    candidates = []
    env_repo = os.environ.get('UNIXNU_TEGRA_NVME_DIR')
    if env_repo:
        candidates.append(Path(env_repo))
    if device:
        candidates.append(Path(device).resolve().parent / 'UniXNU-tegra234-nvme')
    # When copied into <out>/orin/.../tree/scripts, climb until UniXNU-tegra234-nvme exists.
    for base in (Path(__file__).resolve().parent, tree.resolve()):
        for parent in (base, *base.parents):
            candidates.append(parent / 'UniXNU-tegra234-nvme')
    for repo in candidates:
        script = repo / 'scripts/build-tegra-nvme-storage.py'
        if script.is_file():
            return script
    raise SystemExit('build-orin-nvme-storage.py: UniXNU-tegra234-nvme/scripts/build-tegra-nvme-storage.py not found')


def main():
    argv = sys.argv[1:]
    tree = Path.cwd().resolve()
    device = os.environ.get('UNIXNU_DEVICE')
    if '--tree' in argv:
        idx = argv.index('--tree')
        if idx + 1 < len(argv):
            tree = Path(argv[idx + 1]).resolve()
    if '--device' in argv:
        idx = argv.index('--device')
        if idx + 1 < len(argv):
            device = argv[idx + 1]
    script = find_nvme_script(tree, device)
    cmd = [sys.executable, str(script)]
    if '--tree' not in argv:
        cmd += ['--tree', str(tree)]
    if device and '--device' not in argv:
        cmd += ['--device', str(Path(device).resolve())]
    if '--allow-empty-policy' not in argv and (
        os.environ.get('UNIXNU_ALLOW_EMPTY_POLICY') == '1'
        or os.environ.get('ORIN_ALLOW_EMPTY_POLICY') == '1'
    ):
        cmd.append('--allow-empty-policy')
    cmd += argv
    raise SystemExit(subprocess.call(cmd))


if __name__ == '__main__':
    main()
