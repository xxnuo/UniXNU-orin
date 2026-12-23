#!/usr/bin/env python3
"""Build standalone Orin macOS 27.3 (26C5035r) USB XHCI archive (libOrinUsb.a).

Generates OriginalUsbXhciABI.h from usb-xhci-26C5035r.json, compiles
OrinUsbXhci.cpp as a late-registered AppleUSBXHCI subclass, validates all
427 PAC vtable slots and 24 IOService overrides, emits usb-bindings.S and
usb-addresses.S, and archives libOrinUsb.a.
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
DEFAULT_BUILD = '26C5035r'
MANGLED_PARAMS = {
    '': 'v',
    'unsigned long': 'm',
    'uint32_t,uint32_t': 'jj',
    'uint32_t,uint32_t,uint32_t': 'jjj',
    'IOInterruptEventSource *,int': 'P22IOInterruptEventSourcei',
    'void *': 'Pv',
    'void *,uint32_t': 'Pvj',
    'void *,uint32_t,uint32_t': 'Pvjj',
    'void *,uint32_t,uint64_t': 'Pvjy',
}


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
    raise SystemExit('build-orin-usb.py: llvm-objcopy not found (brew install llvm@22)')


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with fixed key, mod 0xffff + 1."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([
        0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79,
        0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4,
    ])
    k0, k1 = struct.unpack('<2Q', key)
    v = [
        0x736f6d6570736575 ^ k0,
        0x646f72616e646f6d ^ k1,
        0x6c7967656e657261 ^ k0,
        0x7465646279746573 ^ k1,
    ]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask
            v[1] = rotl(v[1], 13) ^ v[0]
            v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask
            v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask
            v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask
            v[1] = rotl(v[1], 17) ^ v[2]
            v[2] = rotl(v[2], 32)

    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m
        rounds(2)
        v[0] ^= m
    b = (len(data) << 56) & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b
    rounds(2)
    v[0] ^= b
    v[2] ^= 0xff
    rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


def validate_abi(abi_path):
    abi = json.loads(abi_path.read_text())
    for key in ('kernelcache_sha256', 'collection_slide', 'vtable', 'instance_size',
                'slots', 'base_slots', 'kernel_text', 'methods', 'macros',
                'service_overrides', 'bindings'):
        require(key in abi, f'{abi_path}: missing key {key}')
    slots = abi['slots']
    base_slots = int(abi['base_slots'])
    methods = abi['methods']
    macros = abi['macros']
    require(len(slots) > base_slots, f'{abi_path}: invalid slot count {len(slots)}')
    require(len(methods) == len(slots) - base_slots,
            f'{abi_path}: expected {len(slots) - base_slots} methods, got {len(methods)}')
    for k in range(base_slots, len(slots)):
        sk = str(k)
        require(sk in methods, f'{abi_path}: missing method for slot {k}')
        m = methods[sk]
        mangled = MANGLED_PARAMS.get(m['parameters'])
        require(mangled is not None, f'{abi_path}: unknown param sig {m["parameters"]!r} at slot {k}')
        want = int(slots[k][1], 16)
        got = discriminator(f'_ZN12AppleUSBXHCI{len(m["name"])}{m["name"]}E{mangled}')
        require(got == want, f'{abi_path}: slot {k} discriminator mismatch {got:#x} != {want:#x}')
    for required_macro in ('XHCI_DESIRED_POWER', 'XHCI_READ64', 'XHCI_WRITE64'):
        require(required_macro in macros.values(), f'{abi_path}: missing macro {required_macro}')
    for sym in ('__ZN12AppleUSBXHCIC2EPK11OSMetaClass', '__ZN12AppleUSBXHCID2Ev',
                '__ZN12AppleUSBXHCI10gMetaClassE', '__ZTV12AppleUSBXHCI'):
        require(sym in abi['bindings'], f'{abi_path}: missing binding {sym}')
    return abi


def render_abi_header(abi):
    base_slots = int(abi['base_slots'])
    methods = {int(k): v for k, v in abi['methods'].items()}
    macros = {int(k): v for k, v in abi['macros'].items()}
    lines = [
        '// Generated from usb-xhci-26C5035r.json; opaque private storage only.',
        '#pragma once',
        '#include <IOKit/IOService.h>',
        'class IOInterruptEventSource;',
        f'#define ORIN_USB_XHCI_SIZE {abi["instance_size"]}',
    ]
    for slot in sorted(macros):
        lines.append(f'#define {macros[slot]} {methods[slot]["name"]}')
    lines += [
        'class AppleUSBXHCI : public IOService {',
        ' OSDeclareAbstractStructors(AppleUSBXHCI)',
        f' unsigned char originalPrivate[{abi["instance_size"]} - sizeof(IOService)];',
        'public:',
        ' void free() override;',
        ' bool init(OSDictionary *properties = nullptr) override;',
        ' IOReturn setProperties(OSObject *) override;',
        ' bool didTerminate(IOService *, IOOptionBits, bool *) override;',
        ' void systemWillShutdown(IOOptionBits) override;',
        ' void registerService(IOOptionBits options = 0) override;',
        ' bool start(IOService *) override;',
        ' void stop(IOService *) override;',
        ' bool open(IOService *, IOOptionBits options = 0, void *arg = nullptr) override;',
        ' void close(IOService *, IOOptionBits options = 0) override;',
        ' bool handleOpen(IOService *, IOOptionBits, void *) override;',
        ' void handleClose(IOService *, IOOptionBits) override;',
        ' bool handleIsOpen(const IOService *) const override;',
        ' bool terminate(IOOptionBits options = 0) override;',
        ' bool matchPropertyTable(OSDictionary *, SInt32 *) override;',
        ' bool attach(IOService *) override;',
        ' IOWorkLoop *getWorkLoop() const override;',
        ' IOReturn message(UInt32, IOService *, void *arg = nullptr) override;',
        ' void PMstop() override;',
        ' IOReturn setPowerState(unsigned long, IOService *) override;',
        ' unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;',
        ' unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;',
        ' IOReturn powerStateWillChangeTo(IOPMPowerFlags, unsigned long, IOService *) override;',
        ' IOReturn powerStateDidChangeTo(IOPMPowerFlags, unsigned long, IOService *) override;',
    ]
    for i in range(base_slots, len(abi['slots'])):
        m = methods[i]
        lines.append(f' virtual {m["returns"]} {m["name"]}({m["parameters"]});')
    lines += [
        '};',
        f'static_assert(sizeof(AppleUSBXHCI) == {abi["instance_size"]}, "Original AppleUSBXHCI instance size");',
        '',
    ]
    return '\n'.join(lines)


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


def find_tegra_bpmp_dir(tree=None, device=None):
    candidates = []
    env_dir = os.environ.get('UNIXNU_TEGRA_COMMON_DIR')
    if env_dir:
        candidates.append(Path(env_dir))
    if device:
        candidates.append(Path(device).resolve().parent / 'UniXNU-tegra234-common')
    for base in (ROOT, *([tree.resolve()] if tree else [])):
        for parent in (base, *base.parents):
            candidates.append(parent / 'UniXNU-tegra234-common')
    for repo in candidates:
        p = repo / 'kits/Tegra234Platform'
        if (p / 'TegraBpmp.h').is_file() and (p / 'TegraBpmp.c').is_file():
            return p
    raise SystemExit('build-orin-usb.py: UniXNU-tegra234-common/kits/Tegra234Platform not found')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, help='UniXNU checkout path (for --check-inputs)')
    parser.add_argument('--tree', type=Path, help='UniXNU build tree path (for TegraBpmp.h lookup)')
    parser.add_argument('--device', type=str, help='Device repository path (for TegraBpmp.h lookup)')
    parser.add_argument('--check-inputs', action='store_true', help='Validate sources and ABI JSON without compiling')
    args = parser.parse_args()

    pkg = ROOT / 'kits/orin' if (ROOT / 'kits/orin').is_dir() else ROOT / 'package'
    abi_path = Path(__file__).resolve().with_name(f'usb-xhci-{DEFAULT_BUILD}.json')
    bpmp_dir = find_tegra_bpmp_dir(args.tree, args.device or os.environ.get('UNIXNU_DEVICE'))
    if args.check_inputs:
        required = [
            pkg / 'OrinUsbXhci.h',
            pkg / 'OrinUsbXhci.cpp',
            abi_path,
            Path(__file__).resolve().with_name('gen-orin-usb-abi.py'),
            bpmp_dir / 'TegraBpmp.h',
        ]
        missing = [str(p) for p in required if not p.is_file()]
        if missing:
            parser.error('missing required sources:\n  ' + '\n  '.join(missing))
        abi = validate_abi(abi_path)
        print(f'Orin USB inputs PASS ({len(required)} files, {len(abi["slots"])} slots, '
              f'{len(abi["methods"])} discriminators, {len(abi["service_overrides"])} overrides, bpmp={bpmp_dir})')
        return

    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from kernel_target import ARCH, IOS_VERSION, TRIPLE

    build = os.environ.get('UNIXNU_IPSW_BUILD') or DEFAULT_BUILD
    macos = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
    require(ARCH == 'arm64e' and IOS_VERSION.split('.')[0] == '27' and macos and build == DEFAULT_BUILD,
            f'build-orin-usb.py supports arm64e macOS 27.3 ({DEFAULT_BUILD}) only')

    abi_path = Path(__file__).resolve().with_name(f'usb-xhci-{build}.json')
    abi = validate_abi(abi_path)
    slide = int(abi['collection_slide'], 16)
    base_slots = int(abi['base_slots'])
    xhci_slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    kernel_lo, kernel_hi = (int(x, 16) for x in abi['kernel_text'])
    kernel_text = range(kernel_lo, kernel_hi)

    out = ROOT / 'build/orin-usb'
    out.mkdir(parents=True, exist_ok=True)
    objcopy = find_llvm_objcopy()
    sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    record = json.loads(
        (ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json')
        .read_text().strip().rstrip(',')
    )

    (out / 'OriginalUsbXhciABI.h').write_text(render_abi_header(abi))
    usb_obj = out / 'OrinUsbXhci.o'
    compile_cpp(record, pkg / 'OrinUsbXhci.cpp', usb_obj, ('-I', str(out), '-I', str(pkg), '-I', str(bpmp_dir)))

    raw = usb_obj.read_bytes()
    found = object_symbols(raw)
    bindings = {n: int(v, 16) + slide for n, v in abi['bindings'].items()}
    vt = '__ZTV11OrinUsbXhci'
    own = ('__ZN11OrinUsbXhci', '__ZNK11OrinUsbXhci')
    entries = object_vtable(raw, found, vt, len(xhci_slots) + 1)
    require(all(entries[:len(xhci_slots)]) and not entries[len(xhci_slots)],
            f'{vt}: expected exactly {len(xhci_slots)} AppleUSBXHCI entries')
    for i, (name, word) in enumerate(entries[:len(xhci_slots)]):
        require(
            word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == xhci_slots[i][1],
            f'{vt} slot {i} ({name}) signed with diversity {xhci_slots[i][1]:#x}',
        )
        if '12AppleUSBXHCI' in name:
            require(
                bindings.setdefault(name, xhci_slots[i][0] + slide) == xhci_slots[i][0] + slide,
                f'{name}: disagrees with original AppleUSBXHCI target',
            )
        elif not name.startswith(own):
            require(i < base_slots, f'{vt} slot {i} ({name}) unexpectedly inherited from IOService')

    for i, (target, _) in enumerate(xhci_slots[:base_slots]):
        if target not in kernel_text and i not in (0, 1, 7):
            name = entries[i][0]
            require('12AppleUSBXHCI' in name or name.startswith(own),
                    f'{vt} slot {i} ({name}) misses original override')

    slot_by_div = {d: i for i, (_, d) in enumerate(xhci_slots)}
    for name in sorted({n for n, _, k in found if k == 1 and '12AppleUSBXHCI' in n} - set(bindings)):
        slot = slot_by_div.get(discriminator(name[1:]))
        require(slot is not None, f'{name}: not matched to any AppleUSBXHCI slot')
        bindings[name] = xhci_slots[slot][0] + slide

    data_syms = {'__ZN12AppleUSBXHCI10gMetaClassE', '__ZTV12AppleUSBXHCI'}
    usb_text, usb_addresses = '.text\n.p2align 2\n', ''
    for name, va in sorted(bindings.items()):
        if name in data_syms:
            usb_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            usb_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            usb_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (out / 'usb-bindings.S').write_text(usb_text)
    (out / 'usb-addresses.S').write_text(usb_addresses)
    for stem in ('usb-bindings', 'usb-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', out / f'{stem}.S', '-o', out / f'{stem}.o'])

    usb_late = out / 'OrinUsbXhci.late.o'
    run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_OrinUsbXhci.cpp',
        usb_obj,
        usb_late,
    ])

    archive = out / 'libOrinUsb.a'
    archive.unlink(missing_ok=True)
    run(['xcrun', 'ar', 'rcs', archive, usb_late, out / 'usb-bindings.o', out / 'usb-addresses.o'])
    report = {
        'archive': str(archive),
        'archive_sha256': sha256_file(archive),
        'xhci_bindings': len(bindings),
        'xhci_slots': len(xhci_slots),
        'service_overrides': len(abi['service_overrides']),
        'source_sha256': {
            str(p.relative_to(ROOT)): sha256_file(p)
            for p in (pkg / 'OrinUsbXhci.h', pkg / 'OrinUsbXhci.cpp', abi_path)
            if p.is_file()
        },
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'OrinUsb: {archive} ({len(bindings)} bindings, {len(xhci_slots)} slots PASS)')


if __name__ == '__main__':
    main()
