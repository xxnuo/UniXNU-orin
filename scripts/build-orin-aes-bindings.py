#!/usr/bin/env python3
"""Bind SoftwareAES (NativeAES.o) to verified macOS 27.3 (26C5035r) IOAESAccelerator symbols.

UniXNU's fallback scripts/data/native-aes-original-bindings.S holds iPadOS 17
addresses (e.g. gMetaClass at 0xfffffff006ae52d0), which fault in
OSMetaClass::postModLoad(). These 22 addresses come from 26C5035r
kernelcache.decompressed with collection_slide = 0x1f000000000
(com.apple.iokit.IOCryptoAcceleratorFamily:
  __TEXT_EXEC 0xfffffff00a9d3fd0..0xfffffff00a9d7dc4
  __DATA      0xfffffff00cc20470..0xfffffff00cc20670).
"""
import argparse
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    from kernel_target import TRIPLE
except ImportError:
    TRIPLE = 'arm64e-apple-darwin'

BINDINGS_26C5035R = {
    '__ZN16IOAESAccelerator10gMetaClassE': 0xfffffff00cc205c0,
    '__ZN16IOAESAccelerator10performAESEP18IOMemoryDescriptorS1_yP7IOAESIV14IOAESOperationP12IOAESKeyDatayyPFvPviES7_': 0xfffffff00a9d7478,
    '__ZN16IOAESAccelerator10performAESEPvS0_P4taskyP7IOAESIV14IOAESOperationP12IOAESKeyDataPFvS0_iES0_': 0xfffffff00a9d4eac,
    '__ZN16IOAESAccelerator12_completeAESEP23IOAESAcceleratorCommand': 0xfffffff00a9d56b8,
    '__ZN16IOAESAccelerator12_queueLockedEP23IOAESAcceleratorCommand': 0xfffffff00a9d53f8,
    '__ZN16IOAESAccelerator13_startCommandEv': 0xfffffff00a9d55dc,
    '__ZN16IOAESAccelerator14isKeySupportedEj': 0xfffffff00a9d53d4,
    '__ZN16IOAESAccelerator16getAlgorithmNameEv': 0xfffffff00a9d4560,
    '__ZN16IOAESAccelerator17createSpecialKeysEv': 0xfffffff00a9d590c,
    '__ZN16IOAESAccelerator17performAESQuantumEP23IOAESAcceleratorCommand': 0xfffffff00a9d5390,
    '__ZN16IOAESAccelerator18completeAESQuantumEP23IOAESAcceleratorCommand': 0xfffffff00a9d5294,
    '__ZN16IOAESAccelerator18disableHardwareKeyEj': 0xfffffff00a9d53cc,
    '__ZN16IOAESAccelerator19getSupportedOptionsEv': 0xfffffff00a9d53e0,
    '__ZN16IOAESAccelerator19performImmediateAESEP23IOAESAcceleratorCommand': 0xfffffff00a9d53bc,
    '__ZN16IOAESAccelerator20callPlatformFunctionEPK8OSSymbolbPvS3_S3_S3_': 0xfffffff00a9d4d4c,
    '__ZN16IOAESAccelerator5startEP9IOService': 0xfffffff00a9d4570,
    '__ZN16IOAESAcceleratorC2EPK11OSMetaClass': 0xfffffff00a9d4024,
    '__ZN16IOAESAcceleratorD0Ev': 0xfffffff00a9d40a4,
    '__ZN16IOAESAcceleratorD1Ev': 0xfffffff00a9d409c,
    '__ZN16IOAESAcceleratorD2Ev': 0xfffffff00a9d4094,
    '__ZNK16IOAESAccelerator11getWorkLoopEv': 0xfffffff00a9d4e74,
    '__ZNK16IOAESAccelerator12getMetaClassEv': 0xfffffff00a9d4104,
}


def render_assemblies():
    targets = []
    stubs = ['.section __TEXT_EXEC,__text,regular,pure_instructions\n']
    for name, addr in sorted(BINDINGS_26C5035R.items()):
        if name.endswith('10gMetaClassE'):
            targets.append(f'.globl {name}\n.set {name}, {addr:#x}\n')
            continue
        targets.append(f'.globl {name}.original\n.set {name}.original, {addr:#x}\n')
        stubs.append(
            f'.globl {name}\n'
            '.p2align 2\n'
            f'{name}:\n'
            '\tbti c\n'
            f'\tb {name}.original\n'
        )
    return ''.join(targets), ''.join(stubs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--objects-dir', type=Path, default=ROOT / 'build/software-aes')
    parser.add_argument('--print-asm', action='store_true', help='Print generated assembly and exit')
    args = parser.parse_args()

    targets_asm, stubs_asm = render_assemblies()
    if args.print_asm:
        sys.stdout.write('# --- original-targets.S ---\n' + targets_asm)
        sys.stdout.write('# --- original-stubs.S ---\n' + stubs_asm)
        return

    out = args.objects_dir
    out.mkdir(parents=True, exist_ok=True)
    native_obj = out / 'NativeAES.o'
    if not native_obj.is_file():
        raise SystemExit(f'build-orin-aes-bindings.py: missing {native_obj}')
    targets_src = out / 'original-targets.S'
    stubs_src = out / 'original-stubs.S'
    targets_obj = out / 'original-targets.o'
    stubs_obj = out / 'original-stubs.o'
    targets_src.write_text(targets_asm)
    stubs_src.write_text(stubs_asm)
    for src, obj in ((targets_src, targets_obj), (stubs_src, stubs_obj)):
        subprocess.run(
            ['xcrun', 'clang', '-target', TRIPLE, '-Werror', '-Wno-incompatible-sysroot', '-c', src, '-o', obj],
            check=True,
        )
    archive = out / 'libSoftwareAES.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', archive, native_obj, stubs_obj, targets_obj], check=True)
    print(f'PASS: {len(BINDINGS_26C5035R)} Orin macOS 27.3 (26C5035r) IOAESAccelerator bindings')


if __name__ == '__main__':
    main()
