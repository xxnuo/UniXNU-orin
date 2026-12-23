#!/usr/bin/env python3
"""Standalone builder for Orin Tegra234 HDA kernel archive and macOS HAL bundle.

Usage:
  build-orin-audio.py --check-inputs
  build-orin-audio.py OUTDIR [TARGET]                   # UniXNU audio_tool contract (macOS HAL bundle)
  build-orin-audio.py --kernel-archive [--tree TREE]    # Build build/orin-audio/libOrinAudio.a on macOS host
  build-orin-audio.py --kernel-archive --with-bpmp      # Include TegraBpmp.o if not linked via libNvidiaGpu.a
"""
from __future__ import annotations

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

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "kits/orin" if (ROOT / "kits/orin").is_dir() else ROOT / "package"
HAL = ROOT / "hal"
LLVM_OBJCOPY_DIRS = (
    "/opt/homebrew/opt/llvm@22/bin",
    "/opt/homebrew/opt/llvm/bin",
    "/usr/local/opt/llvm@22/bin",
    "/usr/local/opt/llvm/bin",
)


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def find_llvm_objcopy() -> str:
    found = shutil.which("llvm-objcopy")
    if found:
        return found
    found = shutil.which("llvm-objcopy", path=os.pathsep.join(LLVM_OBJCOPY_DIRS))
    if found:
        return found
    raise SystemExit("build-orin-audio.py: llvm-objcopy not found (brew install llvm@22)")


def find_tegra_bpmp_dir(tree: Path | None, device: str | None) -> Path:
    candidates = []
    env_dir = os.environ.get("UNIXNU_TEGRA_COMMON_DIR")
    if env_dir:
        candidates.append(Path(env_dir))
    if device:
        candidates.append(Path(device).resolve().parent / "UniXNU-tegra234-common")
    for base in (ROOT, *( [tree.resolve()] if tree else [] )):
        for parent in (base, *base.parents):
            candidates.append(parent / "UniXNU-tegra234-common")
    for repo in candidates:
        p = repo / "kits/Tegra234Platform"
        if (p / "TegraBpmp.h").is_file() and (p / "TegraBpmp.c").is_file():
            return p
    raise SystemExit("build-orin-audio.py: UniXNU-tegra234-common/kits/Tegra234Platform not found")


def check_inputs(tree: Path | None, device: str | None) -> None:
    required = [
        PACKAGE / "OrinHdaAudio.h",
        PACKAGE / "OrinHdaAudio.cpp",
        HAL / "OrinAudioPlugIn.c",
        HAL / "Info.plist",
        ROOT / "tests/test_hda_audio.cpp",
    ]
    missing = [str(p) for p in required if not p.is_file()]
    bpmp_dir = find_tegra_bpmp_dir(tree, device)
    if missing:
        raise SystemExit("build-orin-audio.py: missing required sources:\n  " + "\n  ".join(missing))
    info = plistlib.loads((HAL / "Info.plist").read_bytes())
    if info.get("CFBundleExecutable") != "OrinAudio":
        raise SystemExit("build-orin-audio.py: unexpected CFBundleExecutable in hal/Info.plist")
    if info.get("CFPlugInFactories", {}).get("9E4B2F1A-6C3D-4A8B-8E7F-1D5C9A2B4E60") != "OrinAudio_Create":
        raise SystemExit("build-orin-audio.py: CFPlugInFactories mismatch in hal/Info.plist")
    print(f"Orin audio inputs PASS ({len(required)} files + {bpmp_dir}/TegraBpmp.{{h,c}} verified)")


def build_hal_bundle(out: Path, target: str) -> None:
    if "-apple-macos" not in target:
        raise SystemExit(f"build-orin-audio.py: expected macOS target, got {target!r}")
    out = out.resolve()
    mac_sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
    bundle = out / "OrinAudio.driver"
    shutil.rmtree(bundle, ignore_errors=True)
    macos_dir = bundle / "Contents/MacOS"
    macos_dir.mkdir(parents=True)

    # Keep temporary header symlink directory inside out/.headers (no /tmp).
    hdr_root = out / ".headers"
    shutil.rmtree(hdr_root, ignore_errors=True)
    ca_dir = hdr_root / "CoreAudio"
    ca_dir.mkdir(parents=True)
    try:
        src_hdr = Path(mac_sdk) / "System/Library/Frameworks/CoreAudio.framework/Headers"
        for name in ("AudioServerPlugIn.h", "AudioHardwareBase.h", "AudioHardware.h"):
            (ca_dir / name).symlink_to(src_hdr / name)
        executable = macos_dir / "OrinAudio"
        subprocess.run([
            "xcrun", "clang", "-target", target, "-isysroot", mac_sdk,
            "-I", str(hdr_root), "-I", str(PACKAGE),
            "-O2", "-g0", "-Wall", "-Wextra", "-Werror",
            "-bundle", "-fvisibility=hidden",
            "-framework", "CoreFoundation", "-framework", "IOKit",
            str(HAL / "OrinAudioPlugIn.c"), "-o", str(executable),
        ], check=True)
    finally:
        shutil.rmtree(hdr_root, ignore_errors=True)

    info = plistlib.loads((HAL / "Info.plist").read_bytes())
    info["CFBundleSupportedPlatforms"] = ["MacOSX"]
    info.pop("MinimumOSVersion", None)
    m = re.search(r"macos([0-9.]+)", target)
    info["LSMinimumSystemVersion"] = m.group(1) if m else "27.0"
    (bundle / "Contents/Info.plist").write_bytes(plistlib.dumps(info))

    pagesize = os.environ.get("UNIXNU_PAGE_SIZE", "16384")
    if pagesize not in ("4096", "16384"):
        raise SystemExit(f"UNIXNU_PAGE_SIZE must be 4096 or 16384, got {pagesize!r}")
    subprocess.run([
        "codesign", "--force", "--sign", "-", "--pagesize", pagesize,
        "--identifier", "org.unixnu.orin.audio", str(bundle),
    ], check=True)
    subprocess.run(["codesign", "--verify", "--strict", str(bundle)], check=True)
    detail = subprocess.run(
        ["codesign", "--display", "--verbose=4", str(bundle)],
        capture_output=True, text=True, check=True,
    ).stderr
    m_hash = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M)
    if not m_hash:
        raise SystemExit("build-orin-audio.py: failed to parse CDHash from codesign output")
    cdhash = m_hash.group(1)
    (out / "trust.json").write_text(json.dumps({"cdhash": cdhash}, indent=2) + "\n")
    (out / "extra-bundles.json").write_text("[]\n")
    print(f"{bundle} CDHash {cdhash}")


def compile_xnu_cpp(record: dict, src: Path, dst: Path, sdk: str, extra: list[str]) -> None:
    cmd, args, i = [], record["arguments"], 0
    while i < len(args):
        value = args[i]
        if value == record["file"]:
            cmd.append(str(src))
        elif value == "-o":
            cmd += ["-o", str(dst)]
            i += 1
        elif value in ("-MF", "-MT", "-MJ"):
            i += 1
        elif value == "-Xclang" and i + 1 < len(args) and args[i + 1].startswith("-W"):
            i += 1
        elif not value.startswith("-W"):
            cmd.append(value)
        i += 1
    cmd += [
        "-isysroot", sdk,
        "-Os", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unnecessary-virtual-specifier",
        "-Wno-c99-designator", "-Wno-reorder-init-list",
        "-Wno-deprecated-enum-enum-conversion",
        *extra,
    ]
    subprocess.check_call(cmd, cwd=record["directory"])


def compile_xnu_c(record: dict, src: Path, dst: Path, sdk: str, extra: list[str]) -> None:
    cmd, args, i = [], record["arguments"], 0
    cxx_only = {
        "-fno-exceptions", "-fno-rtti", "-fapple-kext",
        "-fcheck-new", "-fno-builtin-operator-new",
        "--driver-mode=g++", "-fsized-deallocation",
        "-fc++-static-destructors=none",
    }
    while i < len(args):
        value = args[i]
        if i == 0 and value.endswith("clang++"):
            cmd.append(value[:-2])
        elif value == record["file"]:
            cmd.append(str(src))
        elif value == "-o":
            cmd += ["-o", str(dst)]
            i += 1
        elif value in ("-MF", "-MT", "-MJ"):
            i += 1
        elif value == "-xc++":
            cmd.append("-xc")
        elif value == "-x" and i + 1 < len(args) and args[i + 1] == "c++":
            cmd += ["-x", "c"]
            i += 1
        elif value.startswith("-std=c++") or value.startswith("-std=gnu++"):
            cmd.append("-std=c11")
        elif value == "-Xclang" and i + 1 < len(args) and args[i + 1].startswith("-W"):
            i += 1
        elif value in cxx_only:
            pass
        elif not value.startswith("-W"):
            cmd.append(value)
        i += 1
    cmd += ["-isysroot", sdk, "-Os", "-Wall", "-Wextra", "-Werror", *extra]
    subprocess.check_call(cmd, cwd=record["directory"])


def build_kernel_archive(tree: Path, device: str | None, with_bpmp: bool) -> None:
    tree = tree.resolve()
    objcopy = find_llvm_objcopy()
    bpmp_dir = find_tegra_bpmp_dir(tree, device)
    record_path = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
    if not record_path.is_file():
        raise SystemExit(f"build-orin-audio.py: missing {record_path}")
    record = json.loads(record_path.read_text().strip().rstrip(","))
    sdk = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True).strip()

    out = tree / "build/orin-audio"
    out.mkdir(parents=True, exist_ok=True)
    extra = ["-I", str(PACKAGE), "-I", str(bpmp_dir)]
    osfmk = tree / ".cache/xnu-work/osfmk"
    if osfmk.is_dir():
        extra += ["-I", str(osfmk)]

    obj = out / "OrinHdaAudio.o"
    late = out / "OrinHdaAudio.late.o"
    compile_xnu_cpp(record, PACKAGE / "OrinHdaAudio.cpp", obj, sdk, extra)
    subprocess.check_call([
        objcopy,
        "--remove-section=__DATA,__mod_init_func",
        "--globalize-symbol=__GLOBAL__sub_I_OrinHdaAudio.cpp",
        str(obj), str(late),
    ])

    objs = [late]
    if with_bpmp:
        bpmp_obj = out / "TegraBpmp.o"
        compile_xnu_c(record, bpmp_dir / "TegraBpmp.c", bpmp_obj, sdk, ["-I", str(bpmp_dir)])
        objs.append(bpmp_obj)

    archive = out / "libOrinAudio.a"
    archive.unlink(missing_ok=True)
    subprocess.check_call(["xcrun", "ar", "rcs", str(archive), *[str(o) for o in objs]])

    nm_out = subprocess.check_output(["xcrun", "nm", "-m", str(archive)], text=True)
    weak = [ln.strip() for ln in nm_out.splitlines() if "(undefined)" in ln and "weak" in ln]
    if weak:
        raise SystemExit("build-orin-audio.py: forbidden weak undefined imports:\n  " + "\n  ".join(weak))

    report = {
        "archive": str(archive),
        "archive_sha256": sha256_file(archive),
        "with_bpmp": with_bpmp,
        "source_sha256": {
            "OrinHdaAudio.h": sha256_file(PACKAGE / "OrinHdaAudio.h"),
            "OrinHdaAudio.cpp": sha256_file(PACKAGE / "OrinHdaAudio.cpp"),
        },
    }
    (out / "build-report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"OrinAudio: {archive} ({len(objs)} objects, 0 weak undefined imports PASS)")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("positional", nargs="*", help="OUTDIR [TARGET] for UniXNU audio_tool")
    parser.add_argument("--check-inputs", action="store_true", help="Verify sources without compiling")
    parser.add_argument("--kernel-archive", action="store_true", help="Build libOrinAudio.a on macOS host")
    parser.add_argument("--tree", type=Path, default=Path.cwd(), help="UniXNU build tree path")
    parser.add_argument("--device", type=str, default=os.environ.get("UNIXNU_DEVICE"))
    parser.add_argument("--with-bpmp", action="store_true", help="Archive TegraBpmp.o into libOrinAudio.a")
    args = parser.parse_args()

    if args.check_inputs:
        check_inputs(args.tree, args.device)
        return 0
    if args.kernel_archive:
        build_kernel_archive(args.tree, args.device, args.with_bpmp)
        return 0
    if len(args.positional) not in (1, 2):
        parser.error("expected OUTDIR [TARGET], --check-inputs, or --kernel-archive")
    out = Path(args.positional[0])
    target = args.positional[1] if len(args.positional) == 2 else "arm64e-apple-macos27.0"
    build_hal_bundle(out, target)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
