#!/usr/bin/env python3
"""Thin wrapper invoking sibling UniXNU-tegra234-video/scripts/build-tegra-video.py."""
import os
from pathlib import Path
import subprocess
import sys


def find_video_script(tree, device):
    candidates = []
    env_repo = os.environ.get('UNIXNU_TEGRA_VIDEO_DIR')
    if env_repo:
        candidates.append(Path(env_repo))
    if device:
        candidates.append(Path(device).resolve().parent / 'UniXNU-tegra234-video')
    for base in (Path(__file__).resolve().parent, tree.resolve()):
        for parent in (base, *base.parents):
            candidates.append(parent / 'UniXNU-tegra234-video')
    for repo in candidates:
        script = repo / 'scripts/build-tegra-video.py'
        if script.is_file():
            return script
    raise SystemExit('build-orin-video.py: UniXNU-tegra234-video/scripts/build-tegra-video.py not found')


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
    script = find_video_script(tree, device)
    cmd = [sys.executable, str(script)]
    if '--mode' not in argv:
        cmd += ['--mode', 'macos-xnu']
    if '--tree' not in argv and ('--mode' not in argv or 'macos-xnu' in argv):
        cmd += ['--tree', str(tree)]
    if device and '--device' not in argv and ('--mode' not in argv or 'macos-xnu' in argv):
        cmd += ['--device', str(Path(device).resolve())]
    cmd += argv
    raise SystemExit(subprocess.call(cmd))


if __name__ == '__main__':
    main()
