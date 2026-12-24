#!/usr/bin/env python3
"""Build Orin macOS 27.3 (26C5035r) board services archive (libOrinBoardServices.a).

Bundles:
  - AppleKeyStoreState (NativeKeyStoreEvents.late.o + OrinKeyStore.o)
  - OrinEthernet (IOEthernetController en0 validated against net-ether-26C5035r.json)
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
LLVM_OBJCOPY_DIRS = (
    '/opt/homebrew/opt/llvm@22/bin',
    '/opt/homebrew/opt/llvm/bin',
    '/usr/local/opt/llvm@22/bin',
    '/usr/local/opt/llvm/bin',
)


def require(cond, msg):
    if not cond:
        raise SystemExit(msg)


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def find_llvm_objcopy():
    found = shutil.which('llvm-objcopy')
    if found:
        return found
    found = shutil.which('llvm-objcopy', path=os.pathsep.join(LLVM_OBJCOPY_DIRS))
    if found:
        return found
    raise SystemExit('build-orin-board-services.py: llvm-objcopy not found (brew install llvm@22)')


def find_tegra_bpmp_dir(unixnu=None):
    candidates = []
    env_dir = os.environ.get('UNIXNU_TEGRA_COMMON_DIR')
    if env_dir:
        candidates.append(Path(env_dir))
    if unixnu is not None:
        candidates.append(Path(unixnu).resolve().parent / 'UniXNU-tegra234-common')
    for parent in (ROOT, *ROOT.parents):
        candidates.append(parent / 'UniXNU-tegra234-common')
    for repo in candidates:
        p = repo / 'kits/Tegra234Platform'
        if (p / 'TegraBpmp.h').is_file() and (p / 'TegraBpmp.c').is_file():
            return p
    raise SystemExit('build-orin-board-services.py: UniXNU-tegra234-common/kits/Tegra234Platform not found')


def find_qca_bt_dir(unixnu=None):
    candidates = []
    env_dir = os.environ.get('QCA_BLUETOOTH_DIR')
    if env_dir:
        candidates.append(Path(env_dir))
    if unixnu is not None:
        candidates.append(Path(unixnu).resolve() / 'drivers/QcaBluetooth')
    for parent in (ROOT, *ROOT.parents):
        candidates.extend([parent / 'drivers/QcaBluetooth', parent / 'QcaBluetooth'])
    for p in candidates:
        if (p / 'src/qbt_tty.c').is_file() and (p / 'include/qbt_transport.h').is_file():
            return p
    raise SystemExit('build-orin-board-services.py: QcaBluetooth (src/qbt_tty.c) not found; set QCA_BLUETOOTH_DIR')


def macho(data):
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'Expected arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({
                    'name': data[at:at + 16].rstrip(b'\0').decode(),
                    'va': va,
                    'size': length,
                    'fileoff': fileoff,
                    'command_offset': at,
                })
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (
                            found[bits & 0xffffff][0],
                            struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0],
                        )
    return [entries.get(va + 16 + i * 8) for i in range(count)]


def compile_cpp(record, src, dst, extra=()):
    cmd, args, i = [], record['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == record['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += [
        '-Os', '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier',
        '-Wno-c99-designator', '-Wno-reorder-init-list',
        '-Wno-deprecated-enum-enum-conversion',
        '-I', str(ROOT / '.cache/xnu-work/osfmk'),
        *extra,
    ]
    run(cmd, cwd=record['directory'])


def compile_bsd_c(record, src, dst, extra=()):
    cmd, args, i = [], record['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == record['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += [
        '-Os', '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter', '-Wno-sign-compare',
        *extra,
    ]
    run(cmd, cwd=record['directory'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, help='UniXNU checkout path (for --check-inputs)')
    parser.add_argument('--check-inputs', action='store_true', help='Validate sources without compiling')
    args = parser.parse_args()

    if args.check_inputs:
        unixnu = (args.unixnu or (ROOT.parent / 'UniXNU')).resolve()
        pkg = ROOT / 'package' if (ROOT / 'package').is_dir() else ROOT / 'kits/orin'
        required = [
            pkg / 'OrinKeyStore.cpp',
            pkg / 'OrinEthernet.cpp',
            pkg / 'OrinRtl8125.h',
            pkg / 'OrinPlatformMisc.cpp',
            pkg / 'OrinPlatformMisc.h',
            Path(__file__).resolve().with_name('net-ether-26C5035r.json'),
            unixnu / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
            unixnu / 'drivers/AppleKeyStoreState/NativeKeyStoreIdentityFile.h',
        ]
        missing = [str(p) for p in required if not p.is_file()]
        bpmp_dir = find_tegra_bpmp_dir(unixnu)
        if missing:
            parser.error('missing required sources:\n  ' + '\n  '.join(missing))
        print(f'Orin board services inputs PASS ({len(required)} files + {bpmp_dir}/TegraBpmp.{{h,c}} verified)')
        return

    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from kernel_target import ARCH, IOS_VERSION, TRIPLE

    build = os.environ.get('UNIXNU_IPSW_BUILD') or '26C5035r'
    macos = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
    require(ARCH == 'arm64e' and IOS_VERSION.split('.')[0] == '27' and macos and build == '26C5035r',
            'build-orin-board-services.py supports arm64e macOS 27.3 (26C5035r) only')

    kits = ROOT / 'kits/orin'
    out = ROOT / 'build/orin-board-services'
    out.mkdir(parents=True, exist_ok=True)
    objcopy = find_llvm_objcopy()
    sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    macsdk = run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    record = json.loads(
        (ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json')
        .read_text().strip().rstrip(',')
    )

    # 1. AppleKeyStoreState (late metaclass init owned by OrinKeyStore.cpp).
    ks_obj = out / 'OrinKeyStore.o'
    compile_cpp(record, kits / 'OrinKeyStore.cpp', ks_obj, ('-I', str(ROOT / 'drivers/AppleKeyStoreState')))
    print(run([sys.executable, ROOT / 'scripts/build-arm-driver.py', 'AppleKeyStoreState'], text=True), end='')
    keyevents_obj = ROOT / 'build/apple-key-store-state/NativeKeyStoreEvents.o'
    keyevents_late = out / 'NativeKeyStoreEvents.late.o'
    run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
        keyevents_obj,
        keyevents_late,
    ])

    # 2. OrinEthernet (pure IOEthernetController en0 validated against net-ether-26C5035r.json).
    eth_out = out / 'ethernet'
    eth_out.mkdir(parents=True, exist_ok=True)
    eth_abi_path = Path(__file__).resolve().with_name(f'net-ether-{build}.json')
    eth_abi = json.loads(eth_abi_path.read_text())
    slide = int(eth_abi['collection_slide'], 16)
    base_slots = eth_abi.get('base_slots', 272)

    ionet = ROOT / '.cache/IONetworkingFamily-188'
    if not (ionet / 'IONetworkController.h').is_file():
        ionet.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([
            'git', 'clone', '-q', '--depth', '1', '--branch', 'IONetworkingFamily-188',
            'https://github.com/apple-oss-distributions/IONetworkingFamily.git', str(ionet),
        ], check=True)
    ionet_include = eth_out / 'include/IOKit'
    ionet_include.mkdir(parents=True, exist_ok=True)
    if not (ionet_include / 'network').exists():
        (ionet_include / 'network').symlink_to(ionet)

    bpmp_dir = find_tegra_bpmp_dir()
    eth_obj = eth_out / 'OrinEthernet.o'
    compile_cpp(
        record,
        kits / 'OrinEthernet.cpp',
        eth_obj,
        (
            '-I', str(kits),
            '-I', str(bpmp_dir),
            '-I', str(eth_out / 'include'),
            '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers',
            f'-DORIN_ETHERNET_CONTROLLER_SIZE={eth_abi["instance_size"]}',
            f'-DORIN_ETHERNET_INTERFACE_SIZE={eth_abi["interface_instance_size"]}',
        ),
    )

    eth_raw = eth_obj.read_bytes()
    eth_found = object_symbols(eth_raw)
    eth_pure = int(eth_abi['pure_target'], 16)
    eth_bindings = {n: int(v, 16) + slide for n, v in eth_abi['bindings'].items()}
    family = tuple(
        f'{len(c)}{c}' for c in (
            'IONetworkController', 'IOEthernetController', 'IONetworkMedium',
            'IONetworkInterface', 'IOEthernetInterface', 'IOOutputQueue',
        )
    )
    eth_used = {n for n, _, k in eth_found if k == 1 and any(c in n for c in family)}

    eth_slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi['slots']]
    vt = '__ZTV12OrinEthernet'
    own = ('__ZN12OrinEthernet', '__ZNK12OrinEthernet')
    entries = object_vtable(eth_raw, eth_found, vt, len(eth_slots) + 1)
    require(all(entries[:len(eth_slots)]) and not entries[len(eth_slots)],
            f'{vt}: expected exactly {len(eth_slots)} IOEthernetController entries')
    override_slot = {}
    for i, (name, word) in enumerate(entries[:len(eth_slots)]):
        require(
            word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == eth_slots[i][1],
            f'{vt} slot {i} ({name}) signed with diversity {eth_slots[i][1]:#x}',
        )
        if name.startswith(own):
            prefix = own[0] if name.startswith(own[0]) else own[1]
            override_slot[name[len(prefix):]] = i
        elif any(c in name for c in family):
            require(eth_slots[i][0] != eth_pure, f'{vt} slot {i}: abstract original slot is not implemented')
            require(
                eth_bindings.setdefault(name, eth_slots[i][0] + slide) == eth_slots[i][0] + slide,
                f'{vt} slot {i} ({name}) disagrees with original target',
            )
        else:
            require(i < base_slots, f'{vt} slot {i} ({name}) is outside IOService slots ({base_slots})')

    for name in sorted(eth_used - set(eth_bindings)):
        for prefix in ('__ZN20IOEthernetController', '__ZNK20IOEthernetController'):
            if name.startswith(prefix) and name[len(prefix):] in override_slot:
                eth_bindings[name] = eth_slots[override_slot[name[len(prefix):]]][0] + slide
                break
    eth_used.update(e[0] for e in entries[:len(eth_slots)] if not e[0].startswith(own) and any(c in e[0] for c in family))
    missing_eth = sorted(eth_used - set(eth_bindings))
    require(not missing_eth, 'Unbound Ethernet family symbols: ' + ', '.join(missing_eth))

    eth_text, eth_addresses = '.text\n.p2align 2\n', ''
    for name in sorted(eth_used):
        va = eth_bindings[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            eth_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            eth_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            eth_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (eth_out / 'eth-bindings.S').write_text(eth_text)
    (eth_out / 'eth-addresses.S').write_text(eth_addresses)
    for stem in ('eth-bindings', 'eth-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', eth_out / f'{stem}.S', '-o', eth_out / f'{stem}.o'])
    eth_late = eth_out / 'OrinEthernet.late.o'
    run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_OrinEthernet.cpp',
        eth_obj,
        eth_late,
    ])

    # 3. OrinPlatformMisc (Tegra234 RTC wall clock helper).
    misc_obj = out / 'OrinPlatformMisc.o'
    compile_cpp(record, kits / 'OrinPlatformMisc.cpp', misc_obj, ('-I', str(kits), '-I', str(bpmp_dir)))

    # 4. OrinWifiProbe (Phase 1 read-only PCIe C5 + SMMU SID 0x14 + RTL8852BE probe).
    wifi_probe_obj = out / 'OrinWifiProbe.o'
    compile_cpp(record, kits / 'OrinWifiProbe.cpp', wifi_probe_obj, ('-I', str(kits), '-I', str(bpmp_dir)))

    # 5. OrinBuiltinBootArgs (static kernel-only PE_builtin_boot_args[]) +
    #    OrinFairPlayIdentity (deterministic serial/MLB/FairPlay identity).
    bargs_obj = out / 'OrinBuiltinBootArgs.o'
    compile_cpp(record, kits / 'OrinBuiltinBootArgs.cpp', bargs_obj, ('-I', str(kits)))
    fp_id_obj = out / 'OrinFairPlayIdentity.o'
    compile_cpp(record, kits / 'OrinFairPlayIdentity.cpp', fp_id_obj, ('-I', str(kits)))

    # 6. OrinBluetoothHost (/dev/rtkbt_host <-> QcaBluetooth qbt_tty.c /dev/cu.BLTH).
    qca_bt_dir = find_qca_bt_dir()
    bsd_record = json.loads(
        (ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/kern_exec.o.json')
        .read_text().strip().rstrip(',')
    )
    qbt_tty_obj = out / 'qbt_tty.o'
    bt_host_obj = out / 'OrinBluetoothHost.o'
    bt_inc = ('-I', str(kits), '-I', str(qca_bt_dir / 'include'))
    compile_bsd_c(bsd_record, qca_bt_dir / 'src/qbt_tty.c', qbt_tty_obj, bt_inc)
    compile_bsd_c(bsd_record, kits / 'OrinBluetoothHost.c', bt_host_obj, bt_inc)

    archive = out / 'libOrinBoardServices.a'
    archive.unlink(missing_ok=True)
    objects = [ks_obj, keyevents_late, eth_late, eth_out / 'eth-bindings.o', eth_out / 'eth-addresses.o',
               misc_obj, wifi_probe_obj, bargs_obj, fp_id_obj, qbt_tty_obj, bt_host_obj]
    run(['xcrun', 'ar', 'rcs', archive, *objects])
    report = {
        'archive': str(archive),
        'archive_sha256': sha256_file(archive),
        'ethernet_bindings': len(eth_used),
        'ethernet_slots': len(eth_slots),
        'source_sha256': {
            (str(p.relative_to(ROOT)) if p.is_relative_to(ROOT) else str(p)): sha256_file(p)
            for p in (
                kits / 'OrinKeyStore.cpp',
                kits / 'OrinEthernet.cpp',
                kits / 'OrinRtl8125.h',
                kits / 'OrinPlatformMisc.cpp',
                kits / 'OrinPlatformMisc.h',
                kits / 'OrinWifiProbe.cpp',
                kits / 'OrinWifiRtw89.h',
                kits / 'OrinBuiltinBootArgs.cpp',
                kits / 'OrinFairPlayIdentity.cpp',
                kits / 'OrinFairPlayIdentity.h',
                kits / 'OrinBluetoothHost.c',
                kits / 'OrinBluetoothIoctl.h',
                qca_bt_dir / 'src/qbt_tty.c',
                ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
                ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreIdentityFile.h',
                ROOT / 'scripts' / eth_abi_path.name,
            )
            if p.is_file()
        },
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'OrinBoardServices: {archive} (AKS late + {len(eth_used)} Ethernet bindings, {len(eth_slots)} slots PASS)')


if __name__ == '__main__':
    main()
