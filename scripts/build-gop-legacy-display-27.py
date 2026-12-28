#!/usr/bin/env python3
"""Bind UniXNU GopFramebuffer (NativeLegacyDisplay + NativeGOPPresenter) to macOS 27.3 (26C5035r).

Aligned with UniXNU-sheng/scripts/build-gop-legacy-display-27.py, trimmed strictly
to GopFramebuffer + OrinLegacyDisplayProbe + LegacyDisplaySupport27. SoftwareAES
remains owned by build-orin-aes-bindings.py; AppleKeyStoreState and OrinEthernet
are owned by build-orin-board-services.py.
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


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def find_llvm_objcopy():
    found = shutil.which('llvm-objcopy')
    if found:
        return found
    found = shutil.which('llvm-objcopy', path=os.pathsep.join(LLVM_OBJCOPY_DIRS))
    if found:
        return found
    raise SystemExit('build-gop-legacy-display-27.py: llvm-objcopy not found (brew install llvm@22)')


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with fixed key, modulo 0xffff, plus 1."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)

    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = (len(data) << 56) & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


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


def compile_c(src, dst, extra=()):
    rc = json.loads(
        (ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json')
        .read_text().strip().rstrip(',')
    )
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc['file']:
            cmd.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                cmd += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Os', '-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only',
            '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=rc['directory'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--pagesize', type=int, default=int(os.environ.get('UNIXNU_PAGE_SIZE') or '16384'))
    parser.add_argument('--unixnu', type=Path, help='UniXNU checkout path (for --check-inputs)')
    parser.add_argument('--check-inputs', action='store_true', help='Validate sources without compiling')
    args = parser.parse_args()
    require(args.pagesize in (4096, 16384), f'Unsupported --pagesize {args.pagesize}')

    if args.check_inputs:
        unixnu = (args.unixnu or (ROOT.parent / 'UniXNU')).resolve()
        pkg = ROOT / 'package' if (ROOT / 'package').is_dir() else ROOT / 'kits/orin'
        required = [
            pkg / 'OrinLegacyDisplayProbe.cpp',
            pkg / 'LegacyDisplaySupport27.c',
            Path(__file__).resolve().with_name('legacy-display-26C5035r.json'),
            unixnu / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
            unixnu / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp',
            unixnu / 'drivers/GopFramebuffer/NativeGOPWire.h',
            unixnu / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
        ]
        missing = [str(p) for p in required if not p.is_file()]
        if missing:
            parser.error('missing required sources:\n  ' + '\n  '.join(missing))
        print(f'GopFramebuffer legacy display inputs PASS ({len(required)} files verified)')
        return

    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from kernel_target import ARCH, IOS_VERSION, TRIPLE

    build = os.environ.get('UNIXNU_IPSW_BUILD') or '26C5035r'
    macos = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
    require(ARCH == 'arm64e' and IOS_VERSION.split('.')[0] == '27' and macos and build == '26C5035r',
            'This Legacy display builder supports arm64e macOS 27.3 (26C5035r) only.')

    out = ROOT / 'build/native-legacy-display'
    out.mkdir(parents=True, exist_ok=True)
    abi_path = Path(__file__).resolve().with_name(f'legacy-display-{build}.json')
    abi = json.loads(abi_path.read_text())
    base = abi.get('base_slots', 272)
    slide = int(abi['collection_slide'], 16)
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    D, R, N = abi['display'], abi['request'], abi.get('notify', {})
    prototypes = abi['prototypes']
    by_slot = {slot: name for name, slot in abi['methods'].items()}
    pure_target = int(abi['pure_target'], 16)
    pure = {i for i, (t, _) in enumerate(slots) if t == pure_target}

    renames = []
    for base_name, (name, suffix) in abi['names'].items():
        proto = prototypes.get(base_name, '')
        prefix = '_ZNK' if ') const' in proto else '_ZN'
        mangled = f'{prefix}25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
        slot = abi['methods'].get(base_name) or int(base_name[len('opaque'):])
        require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has wrong diversity for slot {slot}')
        if base_name != name:
            renames.append(f'#define {base_name} {name}\n')
    leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
    macos_constants = (
        '#define NATIVE_LEGACY_MACOS 1\n'
        f"static constexpr unsigned kLegacyCurrentSwap={D['current']};\n"
        f"static constexpr unsigned kRequestDropReasons={R.get('drop_reasons', 0)},"
        f"kRequestSwapInfoA={R.get('swap_info_a', 0)},kRequestSwapInfoB={R.get('swap_info_b', 0)};\n"
        f"static constexpr unsigned kLegacySwapInfoTime={D.get('swap_info_time', 0)},"
        f"kLegacySwapInfoHeld={D.get('swap_info_held', 0)};\n"
        f"static constexpr unsigned kNotifyAsyncReference={N.get('async_reference', 0)},"
        f"kNotifyMask={N.get('mask', 0)},kNotifyLastTime={N.get('last_time', 0)};\n"
    )
    protection_define = '#define NATIVE_LEGACY_PROTECTION_BITS 1\n' if 'protectionBits' in abi['methods'] else ''
    if 'clear_up_swap_queue_gated' in abi['methods'] and 'are_timings_enabled' in abi['methods']:
        cancel_define = '#define NATIVE_LEGACY_CLEAR_SWAP_QUEUE 1\n'
    elif 'cancelSwapsAfterTimeout' in abi['methods']:
        cancel_define = '#define NATIVE_LEGACY_CANCEL_SWAPS 1\n'
    else:
        cancel_define = ''
    header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated from {abi_path.name} for macOS 27.3 (26C5035r) IOMobileFramebufferLegacy.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
{cancel_define}{protection_define}{macos_constants}static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
    for i in range(base, len(slots)):
        if i in by_slot:
            header += f' virtual {prototypes[by_slot[i]]};\n'
        elif i in pure:
            header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
        else:
            header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
    header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
    (out / 'OriginalLegacyFramebufferABI.h').write_text(header)

    # Stage a build-time patched NativeLegacyDisplay source for Orin (keeps shared GopFramebuffer clean):
    # - 2-plane 'b3a8' (RGB10A8_2P_XR10), 1-plane 'l10r'/'w30r', and 2-plane/16-line-tiled '&BGA'
    # - 'b3a8' -> BGRA8888 conversion (full-frame and scaled) with aligned 64-bit WC stores
    # - orin-fb: frame %u kind %u lit-pixel telemetry on first 16 frames
    # - Accept non-zero kRequestOptions when legacyHwColorEnabled() is true (no-op color matrix pass-through)
    nld_src = (ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp').read_text()

    def patch_once(text, old, new, label):
        cnt = text.count(old)
        require(cnt == 1, f'build-gop-legacy-display-27.py: patch anchor {label} matched {cnt} times (expected 1)')
        return text.replace(old, new, 1)

    nld_src = patch_once(
        nld_src,
        '''static inline bool nativeBgra(uint32_t format,uint32_t planes) {
    return (format==0x42475241 && !planes) || (format==0x26424741 && planes<=1);
}
// 64-bit RGBA half float ('RGhA', one plane): iPadOS 27's render server picks it for this panel's framebuffer once a Metal device renders
// (every Metal frame was refused while only BGRA was taken). The copy converts it to the scanout's BGRA (convertHalfRows below).
static inline bool nativeHalf(uint32_t format,uint32_t planes) {return format==0x52476841 && !planes;}
static inline bool nativeScanoutFormat(uint32_t format,uint32_t planes) {return nativeBgra(format,planes) || nativeHalf(format,planes);}''',
        '''static inline bool nativeBgra(uint32_t format,uint32_t planes) {
    return (format==0x42475241 && !planes) || (format==0x26424741 && planes<=2);
}
static inline bool nativeB3a8(uint32_t format,uint32_t planes) {
    return (format==0x62336138u && planes<=2u) || ((format==0x6c313072u || format==0x77333072u) && !planes);
}
// 64-bit RGBA half float ('RGhA', one plane): iPadOS 27's render server picks it for this panel's framebuffer once a Metal device renders
// (every Metal frame was refused while only BGRA was taken). The copy converts it to the scanout's BGRA (convertHalfRows below).
static inline bool nativeHalf(uint32_t format,uint32_t planes) {return format==0x52476841 && !planes;}
static inline bool nativeScanoutFormat(uint32_t format,uint32_t planes) {return nativeBgra(format,planes) || nativeHalf(format,planes) || nativeB3a8(format,planes);}
static inline uint64_t nativeEffectiveStride(uint32_t format,uint32_t planes,uint64_t surfW,uint64_t rawStride) {
    if(format==0x62336138u && planes==2u && surfW && rawStride<surfW*4u) return (surfW*4u+63ull)&~63ull;
    if(format==0x26424741u && surfW && rawStride>=surfW*64ull && (rawStride%16ull)==0ull) return rawStride/16ull;
    return rawStride;
}
static inline uint32_t b3a8ToBgra(uint32_t p) {
    return 0xff000000u | (((p>>22)&0xffu)<<16) | (((p>>12)&0xffu)<<8) | ((p>>2)&0xffu);
}
static bool convertB3a8Rows(volatile void *dst,uint64_t dstLength,uint64_t dstStride,const void *src,uint64_t srcLength,uint64_t srcStride,
                            uint32_t width,uint32_t height,bool scanLit,uint64_t litOut[5]) {
    if(dstStride<uint64_t(width)*4 || srcStride<uint64_t(width)*4 || !height ||
       dstStride*(height-1)+uint64_t(width)*4>dstLength || srcStride*(height-1)+uint64_t(width)*4>srcLength)return false;
    if(scanLit){litOut[0]=0;litOut[1]=UINT64_MAX;litOut[2]=UINT64_MAX;litOut[3]=0;litOut[4]=0;}
    const bool wide=!(reinterpret_cast<uintptr_t>(dst)&7) && !(dstStride&7);
    for(uint32_t y=0;y<height;++y) {
        const uint32_t *in=reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(src)+srcStride*y);
        volatile uint32_t *out=reinterpret_cast<volatile uint32_t *>(static_cast<volatile uint8_t *>(dst)+dstStride*y);
        uint32_t x=0;
        if(wide) {
            volatile uint64_t *out64=reinterpret_cast<volatile uint64_t *>(out);
            for(;x+2<=width;x+=2) {
                const uint32_t p0=b3a8ToBgra(in[x]),p1=b3a8ToBgra(in[x+1]);
                if(scanLit) {
                    if(p0&0x00ffffffu){++litOut[0];if(x<litOut[1])litOut[1]=x;if(y<litOut[2])litOut[2]=y;if(x>litOut[3])litOut[3]=x;if(y>litOut[4])litOut[4]=y;}
                    if(p1&0x00ffffffu){++litOut[0];if(x+1<litOut[1])litOut[1]=x+1;if(y<litOut[2])litOut[2]=y;if(x+1>litOut[3])litOut[3]=x+1;if(y>litOut[4])litOut[4]=y;}
                }
                out64[x/2]=uint64_t(p0)|(uint64_t(p1)<<32);
            }
        }
        for(;x<width;++x) {
            const uint32_t p=b3a8ToBgra(in[x]);
            if(scanLit && (p&0x00ffffffu)){++litOut[0];if(x<litOut[1])litOut[1]=x;if(y<litOut[2])litOut[2]=y;if(x>litOut[3])litOut[3]=x;if(y>litOut[4])litOut[4]=y;}
            out[x]=p;
        }
    }
    return true;
}
static int blitScaledB3a8(volatile void *dst,uint64_t dstLen,uint64_t dstStride,uint32_t dispW,uint32_t dispH,
                          const void *src,uint64_t srcLen,uint64_t srcStride,const uint32_t srcRect[4],const uint32_t dstRect[4],
                          uint32_t bg,bool scanLit,uint64_t litOut[5]) {
    if(!native_legacy_scaled_layout(dst,dstLen,dstStride,dispW,dispH,src,srcLen,srcStride,4u,srcRect,dstRect))return 0;
    if(scanLit){litOut[0]=0;litOut[1]=UINT64_MAX;litOut[2]=UINT64_MAX;litOut[3]=0;litOut[4]=0;}
    const uintptr_t dbase=reinterpret_cast<uintptr_t>(dst),sbase=reinterpret_cast<uintptr_t>(src);
    native_legacy_clear_margins(dbase,dstStride,dispW,dispH,dstRect,bg);
    const uint64_t stepX=(uint64_t(srcRect[2])<<32)/dstRect[2],stepY=(uint64_t(srcRect[3])<<32)/dstRect[3];
    const uint64_t baseX=(uint64_t(srcRect[0])<<32)+(stepX>>1);
    uint64_t accY=(uint64_t(srcRect[1])<<32)+(stepY>>1);
    for(uint32_t dy=0;dy<dstRect[3];++dy,accY+=stepY) {
        const uint32_t *in=reinterpret_cast<const uint32_t *>(sbase+uint64_t(uint32_t(accY>>32))*srcStride);
        volatile uint32_t *out=reinterpret_cast<volatile uint32_t *>(dbase+uint64_t(dstRect[1]+dy)*dstStride)+dstRect[0];
        uint64_t accX=baseX;
        for(uint32_t dx=0;dx<dstRect[2];++dx,accX+=stepX) {
            const uint32_t p=b3a8ToBgra(in[uint32_t(accX>>32)]);
            if(scanLit && (p&0x00ffffffu)){++litOut[0];if(dstRect[0]+dx<litOut[1])litOut[1]=dstRect[0]+dx;if(dstRect[1]+dy<litOut[2])litOut[2]=dstRect[1]+dy;if(dstRect[0]+dx>litOut[3])litOut[3]=dstRect[0]+dx;if(dstRect[1]+dy>litOut[4])litOut[4]=dstRect[1]+dy;}
            out[dx]=p;
        }
    }
    return 1;
}
extern "C" volatile uint32_t native_legacy_frame_count;
extern "C" volatile uint32_t native_legacy_present_count;
extern "C" volatile uint32_t native_legacy_lit_seen;
extern "C" void orin_fb_maybe_start_dump(uint64_t litPixels, uint32_t width, uint32_t height, uint64_t rowBytes);''',
        'nativeBgra/nativeHalf/nativeScanoutFormat',
    )

    nld_src = patch_once(
        nld_src,
        '''        const uint32_t format=native_legacy_surface_format(surface),planes=native_legacy_surface_planes(surface);
        const bool half=nativeHalf(format,planes);
        const uint32_t bpp=half?8u:4u;
        uint64_t length=(uint64_t)width*height*4;
        uint64_t sourceStride=native_legacy_surface_stride(surface);''',
        '''        const uint32_t format=native_legacy_surface_format(surface),planes=native_legacy_surface_planes(surface);
        const bool half=nativeHalf(format,planes);
        const bool b3a8=nativeB3a8(format,planes);
        const uint32_t bpp=half?8u:4u;
        uint64_t length=(uint64_t)width*height*4;
        uint64_t sourceStride=nativeEffectiveStride(format,planes,surfW,native_legacy_surface_stride(surface));''',
        'kickOnce sourceStride',
    )

    nld_src = patch_once(
        nld_src,
        '''        if(nativeFull && !bypassThisFrame && native_legacy_gpu_offer(this,memory,sourceStride,width,height,half?halfOfferFormat():NGP_BGRX8888)) {''',
        '''        if(nativeFull && !bypassThisFrame && !b3a8 && native_legacy_gpu_offer(this,memory,sourceStride,width,height,half?halfOfferFormat():NGP_BGRX8888)) {''',
        'kickOnce skip b3a8 gpu offer',
    )

    nld_src = patch_once(
        nld_src,
        '''        if(!nativeFull) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            uint64_t copyStart;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyStart));
            const int blitted=native_legacy_blit_scaled(
                reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                bootMapping->getLength(),video.v_rowBytes,width,height,
                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,
                srcRect,dstRect,half?1:0,half?halfTable():nullptr,0xff000000U);
            if(!blitted) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}
            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(half?9:8);obsPath(half?5:4);
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request,false,mach_absolute_time());
            return;
        }
        if(half) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            uint64_t copyStart;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyStart));
            if(!convertHalfRows(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,
                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}
            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(9);
            obsPath(5);
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request,false,mach_absolute_time());
            return;
        }''',
        '''        const uint32_t presentIdx=native_legacy_present_count;
        native_legacy_present_count=presentIdx+1u;
        const bool scanLit=(presentIdx<24u) || !native_legacy_lit_seen || ((presentIdx&15u)==0u);
        uint64_t litStats[5]={0,UINT64_MAX,UINT64_MAX,0,0};
        if(!nativeFull) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            uint64_t copyStart;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyStart));
            const int blitted=b3a8
                ? blitScaledB3a8(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                    bootMapping->getLength(),video.v_rowBytes,width,height,
                    reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,
                    srcRect,dstRect,0xff000000U,scanLit,litStats)
                : native_legacy_blit_scaled(
                    reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                    bootMapping->getLength(),video.v_rowBytes,width,height,
                    reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,
                    srcRect,dstRect,half?1:0,half?halfTable():nullptr,0xff000000U);
            if(!blitted) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}
            if(scanLit) {
                if(!b3a8 && !half)(void)native_legacy_frame_scan(reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height,litStats);
                native_legacy_frame_observed(b3a8?3u:(half?2u:1u),litStats[0],litStats[1],litStats[2],litStats[3],litStats[4]);
                orin_fb_maybe_start_dump(litStats[0],width,height,video.v_rowBytes);
            }
            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(half?9:8);obsPath(half?5:4);
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request,false,mach_absolute_time());
            return;
        }
        if(b3a8) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            uint64_t copyStart;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyStart));
            if(!convertB3a8Rows(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,
                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height,scanLit,litStats)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}
            if(scanLit) {
                native_legacy_frame_observed(3u,litStats[0],litStats[1],litStats[2],litStats[3],litStats[4]);
                orin_fb_maybe_start_dump(litStats[0],width,height,video.v_rowBytes);
            }
            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(8);
            obsPath(4);
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request,false,mach_absolute_time());
            return;
        }
        if(half) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            uint64_t copyStart;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyStart));
            if(!convertHalfRows(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,
                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}
            if(scanLit) {
                (void)native_legacy_frame_scan(reinterpret_cast<const void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,width,height,litStats);
                native_legacy_frame_observed(2u,litStats[0],litStats[1],litStats[2],litStats[3],litStats[4]);
                orin_fb_maybe_start_dump(litStats[0],width,height,video.v_rowBytes);
            }
            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(9);
            obsPath(5);
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request,false,mach_absolute_time());
            return;
        }''',
        'kickOnce b3a8/half/lit',
    )

    nld_src = patch_once(
        nld_src,
        '''        __asm__ volatile("dsb sy" ::: "memory");
        {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,stored);}
        OSSafeReleaseNULL(source);transferred=true;countFormat(8);obsPath(4);''',
        '''        __asm__ volatile("dsb sy" ::: "memory");
        {uint64_t copyEnd;__asm__ volatile("isb\\n\\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,stored);}
        if(scanLit) {
            (void)native_legacy_frame_scan(reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height,litStats);
            native_legacy_frame_observed(1u,litStats[0],litStats[1],litStats[2],litStats[3],litStats[4]);
            orin_fb_maybe_start_dump(litStats[0],width,height,video.v_rowBytes);
        }
        OSSafeReleaseNULL(source);transferred=true;countFormat(8);obsPath(4);''',
        'kickOnce bgra lit',
    )

    nld_src = patch_once(
        nld_src,
        '''            if(native_legacy_multi_layer_state(updated,completed,background)) {
                reason=3;
                bool options=true;for(unsigned offset=kRequestOptions;offset<=kRequestOptions+8;offset+=4)options=options && word(offset)==0;''',
        '''            if(native_legacy_multi_layer_state(updated,completed,background)) {
                reason=3;
                bool options=true;
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
                if(!legacyHwColorEnabled())
#endif
                for(unsigned offset=kRequestOptions;offset<=kRequestOptions+8;offset+=4)options=options && word(offset)==0;''',
        'validateSwapMultiLayer options',
    )

    nld_src = patch_once(
        nld_src,
        '''                bool options=true;for(unsigned offset=kRequestOptions;offset<=kRequestOptions+8;offset+=4)options=options && word(offset)==0;
                const bool layer0Ok=word(0x268u)==0u && word(0x214u)<=1u &&
                                    (word(0x258u)&0x7fffffffu)==0u && (bytes[0x22du+8u]&1u)==0u;
                if(width && height &&
                   native_legacy_rect_in_bounds(srcRect,16384,16384) &&
                   native_legacy_rect_in_bounds(dstRect,width,height) &&
                   options && layer0Ok && word(kRequestDims)==width && word(kRequestDims+4)==height) {
                    reason=4;
                    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
                    const uint64_t surfW=native_legacy_surface_width(surface),surfH=native_legacy_surface_height(surface);
                    const uint32_t format=native_legacy_surface_format(surface),planes=native_legacy_surface_planes(surface);
                    const uint32_t bpp=nativeHalf(format,planes)?8u:4u;
                    if(native_legacy_rect_in_bounds(srcRect,surfW,surfH) &&
                       nativeScanoutFormat(format,planes) &&
                       memory && memory->metaCast("IOMemoryDescriptor") &&
                       native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,
                           native_legacy_surface_stride(surface),
                           native_legacy_surface_allocation(surface),memory->getLength())) {
                        reason=0;accepted=true;
                        countFormat(nativeHalf(format,planes)?2:format==0x26424741?1:0);
                    } else {
                        if(!nativeScanoutFormat(format,planes)) {countFormat(3);native_legacy_formats[4]=format;}
                        native_legacy_surface_rejected(surfW,surfH,format,planes,native_legacy_surface_stride(surface),
                            native_legacy_surface_allocation(surface),memory?memory->getLength():0);
                    }
                }''',
        '''                bool options=true;
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
                if(!legacyHwColorEnabled())
#endif
                for(unsigned offset=kRequestOptions;offset<=kRequestOptions+8;offset+=4)options=options && word(offset)==0;
                const bool layer0Ok=word(0x268u)==0u && word(0x214u)<=1u &&
                                    (word(0x258u)&0x7fffffffu)==0u && (bytes[0x22du+8u]&1u)==0u;
                if(width && height &&
                   native_legacy_rect_in_bounds(srcRect,16384,16384) &&
                   native_legacy_rect_in_bounds(dstRect,width,height) &&
                   options && layer0Ok && word(kRequestDims)==width && word(kRequestDims+4)==height) {
                    reason=4;
                    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
                    const uint64_t surfW=native_legacy_surface_width(surface),surfH=native_legacy_surface_height(surface);
                    const uint32_t format=native_legacy_surface_format(surface),planes=native_legacy_surface_planes(surface);
                    const uint64_t effStride=nativeEffectiveStride(format,planes,surfW,native_legacy_surface_stride(surface));
                    const uint32_t bpp=nativeHalf(format,planes)?8u:4u;
                    if(native_legacy_rect_in_bounds(srcRect,surfW,surfH) &&
                       nativeScanoutFormat(format,planes) &&
                       memory && memory->metaCast("IOMemoryDescriptor") &&
                       native_legacy_surface_bounds_bpp(srcRect[0]+srcRect[2],srcRect[1]+srcRect[3],bpp,
                           effStride,
                           native_legacy_surface_allocation(surface),memory->getLength())) {
                        reason=0;accepted=true;
                        countFormat(nativeHalf(format,planes)?2:format==0x26424741?1:0);
                    } else {
                        if(!nativeScanoutFormat(format,planes)) {countFormat(3);native_legacy_formats[4]=format;}
                        native_legacy_surface_rejected(surfW,surfH,format,planes,effStride,
                            native_legacy_surface_allocation(surface),memory?memory->getLength():0);
                    }
                }''',
        'validateSwap b3a8/options',
    )

    # Use IOAV colorimetry=1 (standard 8-bit sRGB) rather than 16 (NativeRGB) so macOS 27.3
    # QuartzCore selects 1-plane 32-bit 'BGRA' (MTLPixelFormatBGRA8Unorm=80) instead of 2-plane
    # 10-bit 'b3a8' (RGB10A8_2P_XR10=550), matching UniXNU-sheng/package/ShengExternalDisplay.cpp.
    nld_src = patch_once(
        nld_src,
        'native_legacy_ioav_color(2,8,0,0,0,16,false,nullptr,nullptr,nullptr,nullptr)',
        'native_legacy_ioav_color(2,8,0,0,0,1,false,nullptr,nullptr,nullptr,nullptr)',
        'ioav colorimetry 1',
    )
    nld_src = patch_once(
        nld_src,
        '"DefaultColorSpaceIsSRGB",kOSBooleanFalse',
        '"DefaultColorSpaceIsSRGB",kOSBooleanTrue',
        'default colorspace srgb',
    )

    nld_staged = out / 'NativeLegacyDisplay.orin.cpp'
    nld_staged.write_text(nld_src)
    record = json.loads(
        (ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json')
        .read_text().strip().rstrip(',')
    )
    compile_cpp(record, nld_staged, out / 'NativeLegacyDisplay.o',
                ('-I', str(out), '-I', str(ROOT / 'drivers/GopFramebuffer')))
    obj = out / 'NativeLegacyDisplay.o'
    raw = obj.read_bytes()
    image = macho(raw)
    st = next(p for c, p, _ in image['commands'] if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
    symbols = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
        symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
    vtable = next(va for name, va, _ in symbols if name == '__ZTV19NativeLegacyDisplay')
    entries = {}
    for segment in image['segments']:
        for sec in segment['sections']:
            if sec['va'] <= vtable < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                        entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
    compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
    require(all(compiled) and vtable + 16 + len(slots) * 8 not in entries, f'Exact owned {len(slots)}-entry vtable')
    for i, (name, word) in enumerate(compiled):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
                f'Slot {i} ({name}) signed with IA, address diversity and {slots[i][1]:#x}')
    family = range(*(int(x, 16) for x in abi['family_text']))
    bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
    owned = []
    for i, (name, _) in enumerate(compiled):
        if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
            owned.append(i)
        elif '25IOMobileFramebufferLegacy' in name:
            require(i not in pure, f'No unresolved abstract target at slot {i}')
            require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
            bindings[name] = slots[i][0] + slide
        else:
            require(i < base and slots[i][0] not in family, f'Slot {i} ({name}) inherited unchanged by original family')
    require(pure <= set(owned), 'Every original abstract slot is implemented by NativeLegacyDisplay')
    undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
    require(undefined <= set(bindings), 'Unbound IOMobileFramebufferLegacy imports: ' + ', '.join(sorted(undefined - set(bindings))))

    data_syms = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
    text, addresses = '.text\n.p2align 2\n', ''
    for name, va in sorted(bindings.items()):
        if name in data_syms:
            addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (out / 'original-bindings.S').write_text(text)
    (out / 'original-addresses.S').write_text(addresses)
    sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', out / 'original-bindings.S', '-o', out / 'original-bindings.o'])
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', out / 'original-addresses.S', '-o', out / 'original-addresses.o'])

    objcopy = find_llvm_objcopy()
    late = out / 'NativeLegacyDisplay.late.o'
    run([objcopy, '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.orin.cpp',
         '--redefine-sym', '__GLOBAL__sub_I_NativeLegacyDisplay.orin.cpp=__GLOBAL__sub_I_NativeLegacyDisplay.cpp',
         obj, late])

    print(run([sys.executable, ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
    gop_obj = ROOT / 'build/native-gop-presenter/NativeGOPPresenter.o'
    gop_late = ROOT / 'build/native-gop-presenter/NativeGOPPresenter.late.o'
    run([objcopy, '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp', gop_obj, gop_late])

    record = json.loads(
        (ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json')
        .read_text().strip().rstrip(',')
    )
    kits = ROOT / 'kits/orin'
    extra_cflags = os.environ.get('XNU_EXTRA_CFLAGS', '')
    probe_flags = (
        ('-DXNU_ORIN_NVIDIA_GPU=1',)
        if ('-DXNU_ORIN_NVIDIA_GPU=1' in extra_cflags or
            ('-DXNU_ORIN_NVIDIA_GPU=0' not in extra_cflags and (ROOT / 'build/nvidia-gpu/libNvidiaGpu.a').is_file()))
        else ()
    )
    compile_cpp(record, kits / 'OrinLegacyDisplayProbe.cpp', out / 'OrinLegacyDisplayProbe.o', probe_flags)
    compile_c(kits / 'LegacyDisplaySupport27.c', out / 'LegacyDisplaySupport27.c.o')

    support_cpp = out / 'LegacyDisplaySupport27.cpp'
    support_cpp.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-gop-legacy-display-27.py.
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+16383)&~uint64_t(16383);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    const uint64_t values[]={width,height,stride,4,0x42475241,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("orin-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    printf("orin-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    return memory?memory->getLength():0;
}
extern "C" bool native_dpu_query_ubwc_surface(uint64_t,uint32_t *,uint32_t *,uint32_t *,uint32_t *) {
    return false;
}
extern "C" IOReturn qcom_dsi_backlight_set_level(int32_t) {
    return kIOReturnUnsupported;
}
extern "C" IOReturn sheng_backlight_set_level(int32_t) {
    return kIOReturnUnsupported;
}
extern "C" IOReturn qcom_dsi_backlight_set_nits(int32_t) {
    return kIOReturnUnsupported;
}
''')
    compile_cpp(record, support_cpp, out / 'LegacyDisplaySupport27.o')

    archive = out / 'libNativeLegacyDisplay.late.a'
    archive.unlink(missing_ok=True)
    run([
        'xcrun', 'ar', 'rcs', archive,
        late,
        out / 'original-bindings.o',
        out / 'original-addresses.o',
        out / 'OrinLegacyDisplayProbe.o',
        out / 'LegacyDisplaySupport27.c.o',
        out / 'LegacyDisplaySupport27.o',
        gop_late,
    ])

    tracked = [
        ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
        ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
        ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp',
        ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
        ROOT / 'drivers/GopFramebuffer/NativeDpuBackend.h',
        ROOT / 'drivers/GopFramebuffer/NativeHalfCodes.h',
        ROOT / 'drivers/GopFramebuffer/NativeLatchSchedule.h',
        ROOT / 'drivers/GopFramebuffer/NativeScanReturn.h',
        ROOT / 'drivers/GopFramebuffer/NativeSnapshotPin.h',
        ROOT / 'drivers/GopFramebuffer/NativeTimedPresent.h',
        kits / 'OrinLegacyDisplayProbe.cpp',
        kits / 'LegacyDisplaySupport27.c',
        ROOT / 'scripts' / abi_path.name,
    ]
    report = {
        'archive': str(archive),
        'archive_sha256': sha(archive),
        'build': build,
        'slots': len(slots),
        'owned_slots': len(owned),
        'bindings': len(bindings),
        'source_sha256': {str(p.relative_to(ROOT)): sha(p) for p in tracked if p.is_file()},
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'NativeLegacyDisplay: {archive} ({len(owned)} owned, {len(slots)} slots, {len(bindings)} bindings PASS)')


if __name__ == '__main__':
    main()
