#!/usr/bin/env python3
"""Pack verified GA10B firmware blobs into an NGPUADD2 kernel.macho.gpuaddon.

Reads sizes and SHA-256 digests from proprietary-files.txt (never committing
blobs to git), verifies every file under --firmware-dir, and appends them under
firmware/nvidia/ga10b/ using UniXNU's scripts/addon-add-dir.py format.
"""
import argparse
import hashlib
import importlib.util
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAX_ADDON_BYTES = 64 << 20
DEFAULT_PREFIX = 'firmware/nvidia/ga10b'


def sha256_file(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def parse_manifest(manifest_path, prefix_filter='nvidia/ga10b/'):
    entries = []
    for raw in manifest_path.read_text().splitlines():
        line = raw.strip()
        if not line or line.startswith('#') or line.startswith('@'):
            continue
        rel = line.lstrip('-')
        parts = rel.split('|')
        if len(parts) != 3:
            raise SystemExit(f'{manifest_path}: expected path|size|sha256, got: {line}')
        path_str, size_str, digest = parts
        if path_str.startswith(prefix_filter):
            entries.append((path_str, int(size_str), digest.lower()))
    if not entries:
        raise SystemExit(f'{manifest_path}: no entries matching {prefix_filter}')
    return entries


def load_addon_mod(unixnu):
    path = unixnu / 'scripts/addon-add-dir.py'
    if not path.is_file():
        raise SystemExit(f'addon-add-dir.py not found: {path}')
    spec = importlib.util.spec_from_file_location('unixnu_addon_add_dir', path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, default=ROOT.parent / 'UniXNU', help='UniXNU checkout path')
    parser.add_argument('--manifest', type=Path, default=ROOT / 'proprietary-files.txt',
                        help='Firmware manifest with path|size|sha256 entries')
    parser.add_argument('--firmware-dir', type=Path,
                        help='Root containing nvidia/ga10b/* (default: <unixnu>/.cache/firmware)')
    parser.add_argument('--base', type=Path, help='Existing NGPUADD2 base addon (default: empty NGPUADD2)')
    parser.add_argument('--prefix', default=DEFAULT_PREFIX, help='Target NGPUADD2 path prefix')
    parser.add_argument('--output', type=Path, help='Output NGPUADD2 path')
    parser.add_argument('--verify-only', action='store_true', help='Verify manifest/blobs without writing output')
    args = parser.parse_args()

    unixnu = args.unixnu.resolve()
    fw_root = (args.firmware_dir or (unixnu / '.cache/firmware')).resolve()
    entries = parse_manifest(args.manifest.resolve())

    fw_files = []
    total_raw = 0
    for rel, expected_size, expected_sha in entries:
        src = fw_root / rel
        if not src.is_file():
            raise SystemExit(f'Missing firmware blob: {src}')
        data = src.read_bytes()
        if len(data) != expected_size:
            raise SystemExit(f'{src}: size mismatch (got {len(data)}, expected {expected_size})')
        got_sha = hashlib.sha256(data).hexdigest()
        if got_sha != expected_sha:
            raise SystemExit(f'{src}: sha256 mismatch (got {got_sha}, expected {expected_sha})')
        arc_name = args.prefix.rstrip('/') + '/' + Path(rel).name
        fw_files.append((arc_name, 0o644, data))
        total_raw += len(data)

    print(f'Verified {len(fw_files)} GA10B firmware blobs ({total_raw} bytes raw) from {fw_root}')
    if args.verify_only:
        return
    if not args.output:
        parser.error('--output is required unless --verify-only is set')

    addon_mod = load_addon_mod(unixnu)
    if args.base:
        files = addon_mod.read(args.base.resolve())
    else:
        files = []

    for name, mode, data in fw_files:
        files = [item for item in files if item[0] != name] + [(name, mode, data)]

    out = args.output.resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    addon_mod.write(out, files)

    blob_size = out.stat().st_size
    if blob_size > MAX_ADDON_BYTES:
        out.unlink(missing_ok=True)
        raise SystemExit(f'{out}: {blob_size} bytes exceeds 64 MiB NativeRamBlock/DarwinBoot cap')

    check = addon_mod.read(out)
    if [item[0] for item in check] != [item[0] for item in files]:
        raise SystemExit(f'{out}: round-trip verification failed')
    print(f'Packed {out}: {len(check)} files, {blob_size} bytes, sha256={sha256_file(out)}')


if __name__ == '__main__':
    main()
