#!/usr/bin/env python3
"""Generate AppleUSBXHCI ABI fixture (usb-xhci-26C5035r.json) from macOS 27.3 kernelcache.

Read-only inspector: reads com.apple.driver.usb.AppleUSBXHCI,
com.apple.iokit.IOUSBHostFamily, and com.apple.kernel from a decompressed
arm64e kernelcache using UniXNU's kits/XnuPrelink/kc_image.py.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

DEFAULT_BUILD = '26C5035r'
DEFAULT_SLIDE = 0x1f000000000
DEFAULT_BASE_SLOTS = 272

# Slots overridden or directly invoked by OrinUsbXhci. Their parameter mangling
# feeds clang's ptrauth_string_discriminator hash.
SIGNATURES = {
    287: ('IOReturn', 'unsigned long', 'm'),
    292: ('uint32_t', '', 'v'),
    297: ('IOService *', 'uint32_t,uint32_t,uint32_t', 'jjj'),
    323: ('IOReturn', 'void *', 'Pv'),
    360: ('IOReturn', '', 'v'),
    399: ('IOService *', 'void *,uint32_t,uint32_t', 'Pvjj'),
    419: ('uint64_t', 'void *,uint32_t', 'Pvj'),
    421: ('void', 'void *,uint32_t,uint64_t', 'Pvjy'),
}
MACROS = {
    287: 'XHCI_RAISE_POWER',
    292: 'XHCI_DESIRED_POWER',
    297: 'XHCI_CREATE_DEVICE',
    323: 'XHCI_IO_GATED',
    360: 'XHCI_CREATE_PORTS',
    399: 'XHCI_CREATE_PORT',
    419: 'XHCI_READ64',
    421: 'XHCI_WRITE64',
}
NAMED_METHODS = {
    391: ('isochronousInterrupt', 'void', 'IOInterruptEventSource *,int', 'P22IOInterruptEventSourcei'),
    393: ('ioInterrupt', 'void', 'IOInterruptEventSource *,int', 'P22IOInterruptEventSourcei'),
    398: ('ringDoorbell', 'IOReturn', 'uint32_t,uint32_t', 'jj'),
}
EXPECTED_MACRO_SYMBOLS = {
    287: 'raiseOnePowerStateTo',
    292: 'defaultPowerState',
    297: 'createDevice',
    323: 'ioGated',
    360: 'createPorts',
    391: 'isochronousInterrupt',
    393: 'ioInterrupt',
    398: 'ringDoorbell',
    399: 'createPort',
    419: 'regRead64',
    421: 'regWrite64',
}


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


def find_symbol_addr(sym_map, target):
    for addr, names in sym_map.items():
        if target in names:
            return addr
    raise SystemExit(f'gen-orin-usb-abi.py: missing symbol {target}')


def decode_instance_size(raw, xhci_img, metaclass_c2_addr):
    """Extract `mov w3, #imm16` instance size passed by AppleUSBXHCI::MetaClass::C2."""
    off = xhci_img.offset(metaclass_c2_addr, 64)
    words = struct.unpack_from('<16I', raw, off)
    for word in words:
        # MOVZ Wd, #imm16, LSL #0 with Rd=3 (0x52800003 | (imm16 << 5)).
        if (word & 0xffe0001f) == 0x52800003:
            return (word >> 5) & 0xffff
    raise SystemExit(f'gen-orin-usb-abi.py: could not decode instance size at {metaclass_c2_addr:#x}')


def generate(kc_path, unixnu_path, base_slots, slide):
    sys.path.insert(0, str(unixnu_path / 'kits/XnuPrelink'))
    from kc_image import Image

    raw = kc_path.read_bytes()
    kc = Image(raw)
    fix = kc.fixups()

    _, xhci_fo = kc.entries['com.apple.driver.usb.AppleUSBXHCI']
    _, host_fo = kc.entries['com.apple.iokit.IOUSBHostFamily']
    _, kern_fo = kc.entries['com.apple.kernel']
    xhci_img = Image(raw, xhci_fo)
    host_img = Image(raw, host_fo)
    kern_img = Image(raw, kern_fo)

    kern_text = next(
        (s['va'], s['va'] + s['size'])
        for s in kern_img.segments
        if s['name'] == '__TEXT_EXEC'
    )

    xhci_syms = xhci_img.symbols()
    all_syms = {}
    for img in (xhci_img, host_img):
        for addr, names in img.symbols().items():
            for name in names:
                all_syms.setdefault(addr, name)

    ztv_addr = find_symbol_addr(xhci_syms, '__ZTV12AppleUSBXHCI')
    vt_addr = ztv_addr + 16
    c2_addr = find_symbol_addr(xhci_syms, '__ZN12AppleUSBXHCIC2EPK11OSMetaClass')
    d2_addr = find_symbol_addr(xhci_syms, '__ZN12AppleUSBXHCID2Ev')
    gmeta_addr = find_symbol_addr(xhci_syms, '__ZN12AppleUSBXHCI10gMetaClassE')
    meta_c2_addr = find_symbol_addr(xhci_syms, '__ZN12AppleUSBXHCI9MetaClassC2Ev')
    instance_size = decode_instance_size(raw, xhci_img, meta_c2_addr)

    slots = []
    idx = 0
    while True:
        entry = fix.get(vt_addr + 8 * idx)
        if not entry or entry[1] != 1:
            break
        target, _, _, diversity = entry[:4]
        slots.append([hex(target), hex(diversity)])
        idx += 1

    if len(slots) <= base_slots:
        raise SystemExit(f'gen-orin-usb-abi.py: unexpected slot count {len(slots)} <= {base_slots}')

    for slot, expected_sub in EXPECTED_MACRO_SYMBOLS.items():
        if slot >= len(slots):
            raise SystemExit(f'gen-orin-usb-abi.py: macro slot {slot} out of range ({len(slots)})')
        sym = all_syms.get(int(slots[slot][0], 16), '')
        if expected_sub not in sym:
            raise SystemExit(f'gen-orin-usb-abi.py: slot {slot} symbol {sym!r} does not contain {expected_sub!r}')

    service_overrides = []
    kern_lo, kern_hi = kern_text
    for i in range(base_slots):
        target = int(slots[i][0], 16)
        if i in (0, 1, 7) or (kern_lo <= target < kern_hi):
            continue
        sym = all_syms.get(target)
        if not sym:
            raise SystemExit(f'gen-orin-usb-abi.py: unnamed service override at slot {i} ({target:#x})')
        service_overrides.append(sym)
    service_overrides.sort()

    methods = {}
    for i in range(base_slots, len(slots)):
        want = int(slots[i][1], 16)
        if i in NAMED_METHODS:
            name, returns, params, mangled = NAMED_METHODS[i]
            if discriminator(f'_ZN12AppleUSBXHCI{len(name)}{name}E{mangled}') != want:
                raise SystemExit(f'gen-orin-usb-abi.py: discriminator mismatch for named slot {i} ({name}, {want:#x})')
            methods[str(i)] = {
                'name': name,
                'returns': returns,
                'parameters': params,
            }
            continue
        returns, params, mangled = SIGNATURES.get(i, ('void', '', 'v'))
        for n in range(4000000):
            name = f'opaque{i}_{n}'
            if discriminator(f'_ZN12AppleUSBXHCI{len(name)}{name}E{mangled}') == want:
                methods[str(i)] = {
                    'name': name,
                    'returns': returns,
                    'parameters': params,
                }
                break
        else:
            raise SystemExit(f'gen-orin-usb-abi.py: no discriminator match for slot {i} ({want:#x})')

    return {
        'kernelcache_sha256': hashlib.sha256(raw).hexdigest(),
        'collection_slide': hex(slide),
        'vtable': hex(vt_addr),
        'instance_size': hex(instance_size),
        'slots': slots,
        'base_slots': base_slots,
        'pure_target': '0x0',
        'kernel_text': [hex(kern_lo), hex(kern_hi)],
        'methods': methods,
        'macros': {str(k): v for k, v in MACROS.items()},
        'service_overrides': service_overrides,
        'bindings': {
            '__ZN12AppleUSBXHCIC2EPK11OSMetaClass': hex(c2_addr),
            '__ZN12AppleUSBXHCID2Ev': hex(d2_addr),
            '__ZN12AppleUSBXHCI10gMetaClassE': hex(gmeta_addr),
            '__ZTV12AppleUSBXHCI': hex(ztv_addr),
        },
    }


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        '--kernelcache',
        type=Path,
        default=root.parent / f'UniXNU/out/ipsw/{DEFAULT_BUILD}/kernelcache.decompressed',
        help='Path to decompressed 26C5035r arm64e kernelcache',
    )
    parser.add_argument(
        '--unixnu',
        type=Path,
        default=root.parent / 'UniXNU',
        help='UniXNU checkout containing kits/XnuPrelink/kc_image.py',
    )
    parser.add_argument(
        '--output',
        type=Path,
        default=Path(__file__).resolve().with_name(f'usb-xhci-{DEFAULT_BUILD}.json'),
        help='Output JSON path',
    )
    parser.add_argument('--base-slots', type=int, default=DEFAULT_BASE_SLOTS)
    parser.add_argument('--slide', type=lambda s: int(s, 0), default=DEFAULT_SLIDE)
    parser.add_argument('--stdout', action='store_true', help='Print JSON to stdout instead of writing file')
    args = parser.parse_args()

    abi = generate(args.kernelcache.resolve(), args.unixnu.resolve(), args.base_slots, args.slide)
    text = json.dumps(abi, indent=1) + '\n'
    if args.stdout:
        sys.stdout.write(text)
    else:
        args.output.write_text(text)
        print(f'wrote {args.output} ({len(abi["slots"])} slots, {len(abi["methods"])} methods, '
              f'{len(abi["service_overrides"])} service overrides, size {abi["instance_size"]})')


if __name__ == '__main__':
    main()
