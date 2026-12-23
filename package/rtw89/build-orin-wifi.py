#!/usr/bin/env python3
"""Build Orin macOS 27.3 (26C5035r) Rtw89Wifi archive (libOrinWifi.a).

Bundles:
  - Rtw89Wifi (105 objects: unmodified Linux v7.0.14 rtw89_8852be + mac80211 +
    cfg80211 + portable crypto + Linux KPI shim, internal symbols prefixed _nwk)
  - OrinWifiFirmware.c (VFS loader for /private/var/ngpu/firmware/rtw89/)
  - OrinWifiController.cpp (en1 IOEthernetController + OrinWifiInterface
    IOEthernetInterface + type-0 Apple80211 IOUserClient, validated against
    net-ether-26C5035r.json: 400 controller slots + 346 interface slots)
  - OrinWifiNet.cpp (Apple80211 SIOCGA80211/SIOCSA80211 + en1 data path)
  - OrinWifiRtw89Driver.cpp (PCIe C5 + SMMU SID 0x14 + DesignWare iMSI SPI 54 +
    org.unixnu.wifi.control + nw_wifi_start/step worker, gated by wifi>=2)
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import struct
import subprocess
import sys

MODULE = Path(__file__).resolve().parent
ORIN_REPO = MODULE.parents[1]
LLVM_DIRS = (
    '/opt/homebrew/opt/llvm@22/bin',
    '/opt/homebrew/opt/llvm/bin',
    '/usr/local/opt/llvm@22/bin',
    '/usr/local/opt/llvm/bin',
)

KEEP_SYMS = {
    '_nw_wifi_start', '_nw_wifi_step', '_nw_wifi_stop', '_nw_wifi_stats',
    '_nw_wifi_set_events', '_nw_wifi_scan', '_nw_wifi_scan_frequencies',
    '_nw_wifi_bss_count', '_nw_wifi_bss_get', '_nw_wifi_connect',
    '_nw_wifi_disconnect', '_nw_wifi_teardown_pending', '_nw_wifi_tx',
    '_nw_wifi_status_get', '_nw_wifi_where', '_nw_wifi_power',
    '_nw_wifi_tx_packet', '_nw_wifi_tx_packet_ex', '_nw_wifi_link_state',
    '_nw_wifi_diag_summary', '_nw_wifi_country_get', '_nw_wifi_tx_reasons',
    '_nw_wifi_buffer_stats_get', '_nw_wifi_buffer_pool_configure',
    '_nw_wifi_buffer_pool_trim', '_nw_wifi_irq_mode', '_nw_wifi_irq_pending',
    '_nw_wifi_wait_ms', '_nw_wifi_poll', '_nw_wifi_m3_request',
    '_nw_wifi_m3_state', '_nw_wifi_set_platform', '_nw_wifi_channels_get',
    '_nw_wifi_tx_queue_configure', '_nw_wifi_tx_queue_stats_get',
    '_nw_wifi_control_transport_set', '_nw_wifi_control_attach',
    '_nw_wifi_control_detach', '_nw_wifi_control_receive',
    '_nw_wifi_control_writable', '_nw_wifi_control_stats_get',
}

EXPECTED_XNU_IMPORTS = {
    '_bzero', '_memcmp', '_memcpy', '_memmove', '_memset',
    '_snprintf', '_sscanf', '_strchr', '_strcmp', '_strlen',
    '_strncpy', '_strtoul', '_vsnprintf',
}


def require(cond, msg):
    if not cond:
        raise SystemExit(msg)


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def find_llvm_tool(name):
    found = shutil.which(name)
    if found:
        return found
    found = shutil.which(name, path=os.pathsep.join(LLVM_DIRS))
    if found:
        return found
    raise SystemExit(f'build-orin-wifi.py: {name} not found')


def find_tree_root():
    for candidate in (Path.cwd(), MODULE.parents[2]):
        if (candidate / 'build/xnu').is_dir() or (candidate / 'kits/orin').is_dir():
            return candidate
    return ORIN_REPO


def find_tegra_bpmp_dir(root):
    candidates = []
    env_dir = os.environ.get('UNIXNU_TEGRA_COMMON_DIR')
    if env_dir:
        candidates.append(Path(env_dir))
    for parent in (root, *root.parents, ORIN_REPO, *ORIN_REPO.parents):
        candidates.append(parent / 'UniXNU-tegra234-common')
    for repo in candidates:
        p = repo / 'kits/Tegra234Platform'
        if (p / 'TegraBpmp.h').is_file() and (p / 'TegraBpmp.c').is_file():
            return p
    raise SystemExit('build-orin-wifi.py: UniXNU-tegra234-common/kits/Tegra234Platform not found')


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


def load_rtw89_jobs(module, out):
    trees = {
        'rtw89': ['-I', str(module / 'out/rtw89-src')],
        'mac80211': ['-I', str(module / 'out/mac80211')],
        'cfg80211': ['-I', str(module / 'out/cfg80211')],
        'generated': ['-I', str(module / 'out/cfg80211')],
        'crypto': ['-I', str(module / 'shim/crypto'), '-I', str(module / 'out/crypto')],
    }
    jobs = []
    for line in (module / 'tools/sources.txt').read_text().splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        tree, _, name = line.partition(':') if ':' in line else ('', '', line)
        if tree == 'rtw89':
            src = module / 'out/rtw89-src' / name
        elif tree in ('mac80211', 'cfg80211', 'crypto'):
            src = module / 'out' / tree / name
        elif tree == 'generated':
            src = module / 'out' / name
        else:
            src = module / name
        obj = out / ((tree + '_' if tree else '') + src.stem + '.o')
        extra = trees.get(tree, trees['rtw89'] if name.startswith('src/') else [])
        if name.startswith('src/nw_cfg80211_'):
            extra = trees['cfg80211']
        if name == 'src/nw_fils.c':
            extra = trees['mac80211']
        if name == 'src/nw_crypto_mac80211.c':
            extra = trees['crypto'] + trees['mac80211']
        if tree == 'crypto' and name == 'aes-siv.c':
            extra = [*extra, '-Daes_siv_encrypt=nw_aes_siv_encrypt', '-Daes_siv_decrypt=nw_aes_siv_decrypt']
        jobs.append((line, src, obj, extra))
    return jobs


def compile_rtw89_core(module, out, clang, triple, jobs, rename_syms=True):
    raw = out / 'raw'
    raw.mkdir(parents=True, exist_ok=True)
    resource = run([clang, '-print-resource-dir'], text=True).strip() + '/include'
    flags = [
        '-target', triple, '-mkernel', '-Os', '-g0',
        '-ffreestanding', '-fno-builtin', '-fno-common', '-fno-strict-aliasing', '-fwrapv',
        '-fno-stack-protector', '-Wno-incompatible-pointer-types', '-Wno-error',
        '-fno-delete-null-pointer-checks', '-mgeneral-regs-only', '-momit-leaf-frame-pointer',
        '-std=gnu11', '-w',
        '-DCONFIG_CFG80211=1', '-DCONFIG_MAC80211=1',
        '-DCONFIG_MAC80211_STA_HASH_MAX_SIZE=0', '-DCONFIG_MAC80211_RC_DEFAULT=""',
        '-nostdinc', '-isystem', str(module / 'shim/libc'), '-isystem', resource,
        '-include', 'lx_pci.h',
        '-I', str(module / 'shim/include'), '-I', str(module / 'include'),
        '-I', str(module / 'out/pinned'), '-I', str(module / 'src'), '-I', str(module / 'out'),
    ]

    def build_one(job):
        label, src, obj, extra = job
        raw_obj = raw / obj.name
        cmd = [clang, '-c', *extra, *flags, str(src), '-o', str(raw_obj)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            raise SystemExit(f'compile failed ({label}):\n{r.stderr}')
        return raw_obj, obj

    with ThreadPoolExecutor(8) as pool:
        built = list(pool.map(build_one, jobs))

    llvm_nm = find_llvm_tool('llvm-nm')
    defined, undef = set(), set()
    for raw_obj, _ in built:
        for line in run([llvm_nm, '--defined-only', '-g', raw_obj], text=True).splitlines():
            ps = line.split()
            if ps:
                defined.add(ps[-1])
        for line in run([llvm_nm, '-u', raw_obj], text=True).splitlines():
            ps = line.split()
            if ps:
                undef.add(ps[-1])
    ext = sorted(undef - defined)
    unexpected = sorted(set(ext) - EXPECTED_XNU_IMPORTS)
    require(not unexpected, f'Rtw89Wifi unexpected undefined symbols: {unexpected}')

    objs = []
    if rename_syms:
        objcopy = find_llvm_tool('llvm-objcopy')
        names = sorted(n for n in defined if n not in KEEP_SYMS)
        mapping = out / 'rename.txt'
        mapping.write_text(''.join(f'{n} _nwk{n}\n' for n in names))
        for raw_obj, obj in built:
            shutil.copyfile(raw_obj, obj)
            run([objcopy, f'--redefine-syms={mapping}', obj])
            objs.append(obj)
    else:
        objs = [raw_obj for raw_obj, _ in built]
    return objs, ext


def check_inputs():
    pkg = ORIN_REPO / 'package'
    abi_path = ORIN_REPO / 'scripts/net-ether-26C5035r.json'
    required = [
        MODULE / 'tools/source-lock.json',
        MODULE / 'tools/fetch-sources.py',
        MODULE / 'tools/prepare.sh',
        MODULE / 'tools/sources.txt',
        MODULE / 'include/nw_abi.h',
        MODULE / 'shim/include/linux/iopoll.h',
        MODULE / 'shim/include/linux/ip.h',
        MODULE / 'shim/include/linux/udp.h',
        MODULE / 'shim/include/linux/sort.h',
        MODULE / 'shim/src/rtw89_kpi_delta.c',
        MODULE / 'src/nw_pci.c',
        MODULE / 'src/nw_wifi.c',
        MODULE / 'src/nw_awdl_stub.c',
        pkg / 'OrinWifiRtw89.h',
        pkg / 'OrinWifiFirmware.h',
        pkg / 'OrinWifiKpiDelta.h',
        pkg / 'OrinWifiProbe.cpp',
        pkg / 'OrinWifiFirmware.c',
        pkg / 'OrinWifiController.cpp',
        pkg / 'OrinWifiNet.cpp',
        pkg / 'OrinWifiRtw89Driver.cpp',
        abi_path,
    ]
    missing = [str(p) for p in required if not p.is_file()]
    require(not missing, 'Missing Rtw89Wifi inputs: ' + ', '.join(missing))
    abi = json.loads(abi_path.read_text())
    require(len(abi['slots']) == 400 and len(abi['interface_slots']) == 346,
            'net-ether-26C5035r.json slot counts unexpected')
    jobs = load_rtw89_jobs(MODULE, Path('/dev/null'))
    bpmp = find_tegra_bpmp_dir(ORIN_REPO)
    print(f'Orin Wi-Fi inputs PASS ({len(required)} files, {len(jobs)} core C sources, '
          f'400 ctrl slots + 346 iface slots, bpmp={bpmp})')


def host_compile_check(out_dir):
    check_inputs()
    require((MODULE / 'out/rtw89-src/core.c').is_file(),
            'Run package/rtw89/tools/fetch-sources.sh && prepare.sh first')
    out = Path(out_dir).resolve()
    out.mkdir(parents=True, exist_ok=True)
    jobs = load_rtw89_jobs(MODULE, out)
    objs, ext = compile_rtw89_core(MODULE, out, 'clang', 'arm64-apple-darwin', jobs, rename_syms=True)
    print(f'Host compile check PASS ({len(objs)} prefixed Mach-O objects, {len(ext)} XNU libc imports, 0 unresolved)')


def compile_cpp(root, record, src, dst, extra=()):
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
        elif value == '-Xclang' and i + 1 < len(args) and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += [
        '-Os', '-Wall', '-Wextra', '-Werror',
        '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier',
        '-Wno-c99-designator', '-Wno-reorder-init-list',
        '-Wno-deprecated-enum-enum-conversion',
        '-I', str(root / '.cache/xnu-work/osfmk'),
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
        elif value == '-Xclang' and i + 1 < len(args) and args[i + 1].startswith('-W'):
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


def build_macos_archive():
    root = find_tree_root()
    kits = root / 'kits/orin' if (root / 'kits/orin').is_dir() else MODULE.parent
    out = root / 'build/orin-wifi'
    out.mkdir(parents=True, exist_ok=True)
    build = os.environ.get('UNIXNU_IPSW_BUILD', '26C5035r')
    triple = os.environ.get('UNIXNU_KERNEL_TRIPLE', 'arm64e-apple-ios27.0')
    clang = run(['xcrun', '-f', 'clang'], text=True).strip()
    sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    macsdk = run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    objcopy = find_llvm_tool('llvm-objcopy')
    llvm_nm = find_llvm_tool('llvm-nm')

    # 1. Fetch & prepare Linux v7.0.14 rtw89/mac80211/cfg80211 + compile 105 prefixed objects.
    run(['bash', str(MODULE / 'tools/fetch-sources.sh')])
    run(['bash', str(MODULE / 'tools/prepare.sh')])
    jobs = load_rtw89_jobs(MODULE, out / 'rtw89-core')
    core_objs, ext_imports = compile_rtw89_core(MODULE, out / 'rtw89-core', clang, triple, jobs, rename_syms=True)

    # 2. Load XNU C++ and BSD C compile records.
    xnu_obj = root / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
    cpp_rec = json.loads((xnu_obj / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
    c_rec = json.loads((xnu_obj / 'bsd/DEVELOPMENT/kern_exec.o.json').read_text().strip().rstrip(','))
    bpmp_dir = find_tegra_bpmp_dir(root)

    # 3. Compile OrinWifiFirmware.c (BSD VFS), OrinWifiNet.cpp, OrinWifiRtw89Driver.cpp.
    fw_obj = out / 'OrinWifiFirmware.o'
    compile_bsd_c(c_rec, kits / 'OrinWifiFirmware.c', fw_obj, ('-I', str(kits)))

    inc_common = ('-I', str(kits), '-I', str(MODULE / 'include'), '-I', str(bpmp_dir))
    net_obj = out / 'OrinWifiNet.o'
    compile_cpp(root, cpp_rec, kits / 'OrinWifiNet.cpp', net_obj, inc_common)

    drv_obj = out / 'OrinWifiRtw89Driver.o'
    compile_cpp(root, cpp_rec, kits / 'OrinWifiRtw89Driver.cpp', drv_obj, inc_common)

    # 4. Compile OrinWifiController.cpp (en1 IOEthernetController + OrinWifiInterface)
    #    and validate BOTH vtables (400 controller slots + 346 interface slots) against net-ether-26C5035r.json.
    abi_path = (root / 'scripts' / f'net-ether-{build}.json')
    if not abi_path.is_file():
        abi_path = ORIN_REPO / 'scripts' / f'net-ether-{build}.json'
    eth_abi = json.loads(abi_path.read_text())
    slide = int(eth_abi['collection_slide'], 16)
    base_slots = eth_abi.get('base_slots', 272)
    ionet = root / '.cache/IONetworkingFamily-188'
    require((ionet / 'IONetworkController.h').is_file(), 'IONetworkingFamily-188 cache missing (build-orin-board-services.py first)')
    ionet_inc = out / 'include/IOKit'
    ionet_inc.mkdir(parents=True, exist_ok=True)
    if not (ionet_inc / 'network').exists():
        (ionet_inc / 'network').symlink_to(ionet)

    ctrl_obj = out / 'OrinWifiController.o'
    compile_cpp(
        root,
        cpp_rec,
        kits / 'OrinWifiController.cpp',
        ctrl_obj,
        (
            '-I', str(kits),
            '-I', str(out / 'include'),
            '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers',
            f'-DORIN_WIFI_CONTROLLER_SIZE={eth_abi["instance_size"]}',
            f'-DORIN_WIFI_INTERFACE_SIZE={eth_abi["interface_instance_size"]}',
        ),
    )

    raw = ctrl_obj.read_bytes()
    found = object_symbols(raw)
    pure = int(eth_abi['pure_target'], 16)
    bindings = {n: int(v, 16) + slide for n, v in eth_abi['bindings'].items()}
    family = tuple(
        f'{len(c)}{c}' for c in (
            'IONetworkController', 'IOEthernetController', 'IONetworkMedium',
            'IONetworkInterface', 'IOEthernetInterface', 'IOOutputQueue',
        )
    )
    used = {n for n, _, k in found if k == 1 and any(c in n for c in family)}

    for vt_name, own_prefixes, slot_key, base_class in (
        ('__ZTV18OrinWifiController', ('__ZN18OrinWifiController', '__ZNK18OrinWifiController'), 'slots', 'IOEthernetController'),
        ('__ZTV17OrinWifiInterface', ('__ZN17OrinWifiInterface', '__ZNK17OrinWifiInterface'), 'interface_slots', 'IOEthernetInterface'),
    ):
        slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi[slot_key]]
        entries = object_vtable(raw, found, vt_name, len(slots) + 1)
        require(all(entries[:len(slots)]) and not entries[len(slots)],
                f'{vt_name}: expected exactly {len(slots)} {base_class} entries')
        override_slot = {}
        for i, (name, word) in enumerate(entries[:len(slots)]):
            require(
                word >> 63 and (word >> 48) & 1 and ((word >> 49) & 3) == 0 and ((word >> 32) & 0xffff) == slots[i][1],
                f'{vt_name} slot {i} ({name}) diversity mismatch {slots[i][1]:#x}',
            )
            if name.startswith(own_prefixes):
                prefix = own_prefixes[0] if name.startswith(own_prefixes[0]) else own_prefixes[1]
                override_slot[name[len(prefix):]] = i
            elif any(c in name for c in family):
                require(slots[i][0] != pure, f'{vt_name} slot {i}: abstract slot unimplemented')
                require(bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide,
                        f'{vt_name} slot {i} ({name}) disagrees with original target')
            else:
                require(i < base_slots, f'{vt_name} slot {i} ({name}) outside IOService slots')
        for name in sorted(used - set(bindings)):
            for prefix in (f'__ZN{len(base_class)}{base_class}', f'__ZNK{len(base_class)}{base_class}'):
                if name.startswith(prefix) and name[len(prefix):] in override_slot:
                    bindings[name] = slots[override_slot[name[len(prefix):]]][0] + slide
                    break
        used.update(e[0] for e in entries[:len(slots)] if not e[0].startswith(own_prefixes) and any(c in e[0] for c in family))

    missing = sorted(used - set(bindings))
    require(not missing, 'Unbound Wi-Fi Ethernet family symbols: ' + ', '.join(missing))

    # Avoid duplicate global symbols already defined by OrinEthernet in libOrinBoardServices.a.
    existing = set()
    board_eth = root / 'build/orin-board-services/libOrinBoardServices.a'
    if board_eth.is_file():
        for line in run([llvm_nm, '--defined-only', '-g', board_eth], text=True).splitlines():
            ps = line.split()
            if ps:
                existing.add(ps[-1])
    new_used = sorted(n for n in used if n not in existing)
    w_text, w_addrs = '.text\n.p2align 2\n', ''
    for name in new_used:
        va = bindings[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            w_addrs += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            w_addrs += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            w_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (out / 'wifi-eth-bindings.S').write_text(w_text)
    (out / 'wifi-eth-addresses.S').write_text(w_addrs)
    for stem in ('wifi-eth-bindings', 'wifi-eth-addresses'):
        run(['xcrun', 'clang', '-target', triple, '-isysroot', sdk, '-c', out / f'{stem}.S', '-o', out / f'{stem}.o'])

    ctrl_late = out / 'OrinWifiController.late.o'
    run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_OrinWifiController.cpp',
        ctrl_obj,
        ctrl_late,
    ])

    archive = out / 'libOrinWifi.a'
    archive.unlink(missing_ok=True)
    all_objs = [
        *core_objs, fw_obj, net_obj, drv_obj, ctrl_late,
        out / 'wifi-eth-bindings.o', out / 'wifi-eth-addresses.o',
    ]
    run(['xcrun', 'ar', 'rcs', archive, *all_objs])
    report = {
        'archive': str(archive),
        'archive_sha256': sha256_file(archive),
        'rtw89_core_objects': len(core_objs),
        'xnu_libc_imports': ext_imports,
        'wifi_eth_new_bindings': len(new_used),
        'controller_slots': len(eth_abi['slots']),
        'interface_slots': len(eth_abi['interface_slots']),
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'OrinWifi: {archive} ({len(core_objs)} Rtw89Wifi objs + {len(new_used)} new eth bindings, '
          f'400+346 slots PASS)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check-inputs', action='store_true')
    parser.add_argument('--host-compile-check', metavar='OUTDIR',
                        help='Compile all 105 Rtw89Wifi C objects locally with host clang and verify 0 unresolved symbols')
    args = parser.parse_args()
    if args.check_inputs:
        check_inputs()
    elif args.host_compile_check:
        host_compile_check(args.host_compile_check)
    else:
        build_macos_archive()


if __name__ == '__main__':
    main()
