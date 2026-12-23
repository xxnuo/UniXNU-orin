// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Tegra234 HDA core (package/OrinHdaAudio.h).
// Build: clang++ -std=c++20 -Wall -Wextra -Werror -Ipackage tests/test_hda_audio.cpp -o .tmp/test_hda_audio

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#include "OrinHdaAudio.h"

using namespace orin_hda;

namespace {

struct FakeMmio {
    uint8_t regs[kHdaMmioSize] = {};
    std::vector<uint32_t> bar0Writes;
    uint32_t corbBuf[kMaxCorbEntries] = {};
    uint32_t rirbBuf[kMaxRirbEntries * 2U] = {};
    uint32_t rirbWp = 0U;
    uint32_t lastHostIntr = 0U;
    uint8_t scratch0[4] = {0, 0, 0, 0x80};
    uint8_t dipBytes[16] = {};
    uint8_t dipIdx = 0U;
    uint8_t dipXmit = 0U;
    uint16_t cvtFmt = 0U;
    uint8_t cvtStream = 0U;
    uint8_t cvtChans = 0U;
    uint8_t pinCtl = 0U;
    uint8_t pinDevSel = 0U;
    uint8_t pinConnSel = 0U;
    uint8_t slotMap[8] = {};
    bool sinkPresent = true;
    std::vector<uint8_t> eld;
};

uint8_t fakeRead8(void *c, uint32_t off) {
    return static_cast<FakeMmio *>(c)->regs[off];
}

uint16_t fakeRead16(void *c, uint32_t off) {
    auto *m = static_cast<FakeMmio *>(c);
    uint16_t v = 0;
    memcpy(&v, m->regs + off, 2);
    return v;
}

uint32_t fakeRead32(void *c, uint32_t off) {
    auto *m = static_cast<FakeMmio *>(c);
    uint32_t v = 0;
    memcpy(&v, m->regs + off, 4);
    return v;
}

void pushRirb(FakeMmio *m, uint32_t resp, uint32_t respEx) {
    m->rirbWp = (m->rirbWp + 1U) % kMaxRirbEntries;
    m->rirbBuf[m->rirbWp * 2U] = resp;
    m->rirbBuf[m->rirbWp * 2U + 1U] = respEx;
    const uint16_t wp = uint16_t(m->rirbWp);
    memcpy(m->regs + barReg(kRegRirbWp), &wp, 2);
}

void handleFakeVerb(FakeMmio *m, uint32_t cmd) {
    const uint8_t cad = uint8_t((cmd >> 28) & 0xFU);
    const uint8_t nid = uint8_t((cmd >> 20) & 0x7FU);
    const uint32_t verb = (cmd >> 8) & 0xFFFU;
    const uint16_t payload = uint16_t(cmd & 0xFFFFU);
    uint32_t resp = 0U;

    // Emit one unsolicited event first to verify poll loop skips it.
    if (verb == kVerbParameters && payload == kParVendorId) {
        pushRirb(m, 0xDEADBEEFU, kRirbExUnsolEv | cad);
    }

    if (verb == kVerbParameters) {
        const uint8_t par = uint8_t(payload & 0xFFU);
        if (nid == 0U && par == kParVendorId) resp = 0x10DE0031U; /* Tegra234 HDMI/DP */
        else if (nid == 0U && par == kParNodeCount) resp = (1U << 16) | 1U; /* AFG=1 */
        else if (nid == 1U && par == kParFunctionType) resp = kGrpAudioFunction;
        else if (nid == 1U && par == kParNodeCount) resp = (4U << 16) | 4U; /* NIDs 4,5,6,7 */
        else if (nid == 4U && par == kParAudioWidgetCap) resp = (kWidAudOut << kWcapTypeShift) | kWcapDigital;
        else if (nid == 5U && par == kParAudioWidgetCap) resp = (kWidAudOut << kWcapTypeShift) | kWcapDigital;
        else if (nid == 6U && par == kParAudioWidgetCap) resp = (kWidPin << kWcapTypeShift) | kWcapDigital | kWcapConnList | kWcapOutAmp;
        else if (nid == 7U && par == kParAudioWidgetCap) resp = (kWidPin << kWcapTypeShift) | kWcapDigital | kWcapConnList | kWcapOutAmp;
        else if ((nid == 6U || nid == 7U) && par == kParPinCap) resp = kPinCapHdmi | kPinCapDp;
        else if ((nid == 6U || nid == 7U) && par == kParConnListLen) resp = 2U;
        else if ((nid == 6U || nid == 7U) && par == kParDevListLen) resp = 1U; /* 2 MST entries */
    } else if (verb == kVerbGetConfigDef) {
        resp = 0x18560010U; /* connected digital HDMI/DP port */
    } else if (verb == kVerbGetConnectList) {
        resp = 0x00000504U; /* converters 4 and 5 */
    } else if (verb == kVerbGetPinSense) {
        if (m->sinkPresent && nid == 7U && m->pinDevSel == 1U) {
            resp = kPinSensePresence | kPinSenseEldv;
        }
    } else if (verb == kVerbGetHdmiDipSize) {
        resp = uint32_t(m->eld.size());
    } else if (verb == kVerbGetHdmiEldd) {
        const size_t idx = size_t(payload & 0xFFU);
        if (idx < m->eld.size()) resp = kElddValid | m->eld[idx];
    } else if (verb == kNvGetScratch0) {
        resp = uint32_t(m->scratch0[0]) | (uint32_t(m->scratch0[1]) << 8) |
               (uint32_t(m->scratch0[2]) << 16) | (uint32_t(m->scratch0[3]) << 24);
    } else if (verb == kNvSetScratch0Byte0) {
        m->scratch0[0] = uint8_t(payload & 0xFFU);
    } else if (verb == kNvSetScratch0Byte1) {
        m->scratch0[1] = uint8_t(payload & 0xFFU);
    } else if (verb == kNvSetScratch0Byte2) {
        m->scratch0[2] = uint8_t(payload & 0xFFU);
    } else if (verb == kNvSetScratch0Byte3) {
        m->scratch0[3] = uint8_t(payload & 0xFFU);
    } else if (verb == kNvSetHostIntr) {
        m->lastHostIntr = uint32_t(payload & 0xFFU);
    } else if (verb == kVerbSetDeviceSel) {
        m->pinDevSel = uint8_t(payload & 0xFFU);
    } else if (verb == kVerbSetConnectSel) {
        m->pinConnSel = uint8_t(payload & 0xFFU);
    } else if (verb == kVerbSetCvtChanCount) {
        m->cvtChans = uint8_t((payload & 0xFU) + 1U);
    } else if (verb == kVerbSetHdmiChanSlot) {
        const uint8_t slot = uint8_t(payload & 0xFU);
        if (slot < 8U) m->slotMap[slot] = uint8_t((payload >> 4) & 0xFU);
    } else if (verb == kVerbSetHdmiDipIdx) {
        m->dipIdx = uint8_t(payload & 0x1FU);
    } else if (verb == kVerbSetHdmiDipData) {
        if (m->dipIdx < sizeof(m->dipBytes)) m->dipBytes[m->dipIdx++] = uint8_t(payload & 0xFFU);
    } else if (verb == kVerbSetHdmiDipXmit) {
        m->dipXmit = uint8_t(payload & 0xFFU);
    } else if (verb == kVerbSetPinCtrl) {
        m->pinCtl = uint8_t(payload & 0xFFU);
    } else if (verb == kVerbSetStreamFormat) {
        m->cvtFmt = payload;
    } else if (verb == kVerbSetChanStreamId) {
        m->cvtStream = uint8_t((payload >> 4) & 0xFU);
    }
    pushRirb(m, resp, cad);
}

void fakeWrite8(void *c, uint32_t off, uint8_t v) {
    auto *m = static_cast<FakeMmio *>(c);
    m->regs[off] = v;
}

void fakeWrite16(void *c, uint32_t off, uint16_t v) {
    auto *m = static_cast<FakeMmio *>(c);
    if (off == barReg(kRegCorbRp) && (v & kCorbRpRst)) {
        v = 0U; /* AZX_DCAPS_CORBRP_SELF_CLEAR */
    }
    if (off == barReg(kRegRirbWp) && (v & kRirbWpRst)) {
        m->rirbWp = 0U;
        v = 0U;
    }
    if (off == barReg(kRegStateSts)) {
        uint16_t cur = 0U;
        memcpy(&cur, m->regs + off, 2);
        cur = uint16_t(cur & ~v);
        memcpy(m->regs + off, &cur, 2);
        return;
    }
    memcpy(m->regs + off, &v, 2);
    if (off == barReg(kRegCorbWp)) {
        const uint16_t rp = v & 0xFFU;
        memcpy(m->regs + barReg(kRegCorbRp), &rp, 2);
        handleFakeVerb(m, m->corbBuf[rp]);
    }
}

void fakeWrite32(void *c, uint32_t off, uint32_t v) {
    auto *m = static_cast<FakeMmio *>(c);
    if (off == kRegCfgBar0) m->bar0Writes.push_back(v);
    memcpy(m->regs + off, &v, 4);
    if (off == barReg(kRegGctl) && (v & kGctlReset)) {
        const uint16_t mask = 0x0001U; /* codec 0 present */
        memcpy(m->regs + barReg(kRegStateSts), &mask, 2);
    }
}

void fakeDelay(void *, uint32_t) {}

struct FakeSmmu {
    uint32_t regs[kSmmuMapBytes / 4U] = {};
};

int smmuRd(void *c, size_t off, uint32_t *out) {
    *out = static_cast<FakeSmmu *>(c)->regs[off / 4U];
    return 0;
}

int smmuWr(void *c, size_t off, uint32_t v) {
    static_cast<FakeSmmu *>(c)->regs[off / 4U] = v;
    return 0;
}

int smmuBar(void *) { return 0; }

std::vector<uint8_t> makeTestEld(uint8_t connType) {
    std::vector<uint8_t> e(28, 0);
    e[0] = uint8_t(kEldVerCea861D << 3);
    e[2] = 6; /* baseline length in dwords */
    e[4] = 4; /* MNL = 4 ("ORIN") */
    e[5] = uint8_t((1U << 4) | (connType << 2)); /* 1 SAD */
    e[7] = 0x01; /* FL/FR */
    e[16] = 0xAB;
    e[17] = 0xCD;
    memcpy(e.data() + 20, "ORIN", 4);
    /* SAD: LPCM, 2ch, 48 kHz (bit 2), 16/24 bit */
    e[24] = uint8_t((kCeaFmtLpcm << 3) | 1U);
    e[25] = 0x07U; /* 32/44.1/48 kHz */
    e[26] = 0x05U; /* 16-bit and 24-bit */
    return e;
}

void testIpfsAndSdoQuirk() {
    FakeMmio m = {};
    const uint32_t cmd0 = kCfgCmdDisableIntr;
    memcpy(m.regs + kRegCfgCmd, &cmd0, 4);
    RegIo io = {&m, fakeRead8, fakeRead16, fakeRead32, fakeWrite8, fakeWrite16, fakeWrite32, fakeDelay};
    assert(initTegraIpfs(io) == Status::Ok);
    assert((fakeRead32(&m, kRegIpfsConfig) & kIpfsEnFpci) != 0U);
    assert((fakeRead32(&m, kRegIpfsIntrMask) & kIpfsEnIntr) != 0U);
    const uint32_t cmd1 = fakeRead32(&m, kRegCfgCmd);
    assert((cmd1 & kCfgCmdDisableIntr) == 0U);
    assert((cmd1 & (kCfgCmdIoSpace | kCfgCmdMemSpace | kCfgCmdBusMaster | kCfgCmdSerr)) == 0x107U);
    assert(m.bar0Writes.size() == 2U);
    assert(m.bar0Writes[0] == 0xFFFFFFFFU);
    assert(m.bar0Writes[1] == (1U << 14));
    assert(fakeRead32(&m, kRegIpfsFpciBar0) == 0x40U);

    // Tegra234 ISS=0 quirk -> SDO0 at index 4 (BAR0 + 0x100).
    assert(outputStreamIndex(0x1001U) == 4U);
    assert(streamRegOffset(outputStreamIndex(0x1001U), 0U) == 0x8100U);
    assert(outputStreamIndex(0x1401U) == 4U);
    assert(outputStreamIndex(0x1201U) == 2U);
}

void testSmmuBypass() {
    FakeSmmu s = {};
    s.regs[kSmmuIdr0 / 4U] = kSmmuIdr0Sms | (8U << 9) | 16U;
    s.regs[kSmmuScr0 / 4U] = (1U << 10); /* USFCFG fault unmatched */
    SmmuIo io = {&s, kSmmuMapBytes, smmuRd, smmuWr, smmuBar};
    SmmuStreamReport rep = {};
    assert(configureSmmuStreamBypass(io, kHdaStreamId, &rep) == Status::Ok);
    assert(rep.action == SmmuStreamAction::MatchedBypass);
    assert((s.regs[kSmmuSmrBase / 4U] & 0xFFFFU) == 0x03U);
    assert((s.regs[kSmmuS2crBase / 4U] & kSmmuS2crTypeMask) == kSmmuS2crTypeBypass);

    // Re-running is idempotent.
    assert(configureSmmuStreamBypass(io, kHdaStreamId, &rep) == Status::Ok);
    assert(rep.action == SmmuStreamAction::MatchedBypass);

    // Pending global fault refuses bypass modification.
    FakeSmmu f = {};
    f.regs[kSmmuIdr0 / 4U] = kSmmuIdr0Sms | (8U << 9) | 16U;
    f.regs[kSmmuGfsr / 4U] = 1U;
    SmmuIo fio = {&f, kSmmuMapBytes, smmuRd, smmuWr, smmuBar};
    assert(configureSmmuStreamBypass(fio, kHdaStreamId, &rep) == Status::Unsupported);
}

void testFormatAndVerbs() {
    uint16_t fmt = 0;
    assert(encodeHdaFormat(48000U, 2U, 16U, &fmt) && fmt == 0x0011U);
    assert(encodeHdaFormat(48000U, 2U, 32U, &fmt) && fmt == 0x0041U);
    assert(encodeHdaFormat(44100U, 2U, 16U, &fmt) && fmt == 0x4011U);
    assert(!encodeHdaFormat(12345U, 2U, 16U, &fmt));

    uint32_t v = 0;
    assert(encodeVerb(0U, 4U, kVerbSetStreamFormat, 0x0011U, &v) && v == 0x00420011U);
    assert(encodeVerb(0U, 4U, kNvSetHostIntr, 0x01U, &v) && v == 0x004F8001U);
    assert(!encodeVerb(0U, 4U, kVerbSetPinCtrl, 0x100U, &v));
}

void testCodecEldAndRouting() {
    FakeMmio m = {};
    m.eld = makeTestEld(kConnTypeDp);
    const uint16_t gcap = 0x1001U; /* 1 OSS, 0 ISS, 64OK */
    memcpy(m.regs + barReg(kRegGcap), &gcap, 2);

    HdaBus bus = {};
    bus.io = {&m, fakeRead8, fakeRead16, fakeRead32, fakeWrite8, fakeWrite16, fakeWrite32, fakeDelay};
    bus.corb = m.corbBuf;
    bus.rirb = m.rirbBuf;
    bus.corbPhys = 0x100000000ULL;
    bus.rirbPhys = 0x100000800ULL;
    bus.posBufPhys = 0x100001000ULL;

    assert(resetLink(bus, true) == Status::Ok);
    assert(bus.sdoIndex == 4U);
    assert(bus.codecMask == 0x0001U);
    assert(initCmdIo(bus) == Status::Ok);

    HdmiRoute route = {};
    assert(discoverHdmiCodec(bus, false, &route) == Status::Ok);
    assert(route.dpMst);
    assert(route.pinNid == 7U);
    assert(route.devId == 1U);
    assert(route.cvtNid == 4U);
    assert(route.eldValid);
    assert(route.connType == kConnTypeDp);
    assert(strcmp(route.eld.monitorName, "ORIN") == 0);
    assert(route.eld.hasLpcm48k && route.eld.hasLpcm16b && route.eld.hasLpcm24b);

    assert(configurePlaybackRoute(bus, route, 1U, kFmt48k2ch16b) == Status::Ok);
    assert(m.cvtFmt == kFmt48k2ch16b);
    assert(m.cvtStream == 1U);
    assert(m.cvtChans == 2U);
    assert(m.slotMap[0] == 0U && m.slotMap[1] == 1U);
    assert(m.pinCtl == kPinCtlOutEn);
    assert(m.dipXmit == kDipXmitBest);
    assert(m.dipBytes[0] == 0x84U && m.dipBytes[1] == 0x1BU && m.dipBytes[2] == 0x44U);
    assert(m.scratch0[0] == 0x11U && m.scratch0[1] == 0x00U);
    assert((m.scratch0[3] & kNvScratchValid) != 0U);
    assert(m.lastHostIntr == 0x01U);

    // Teardown clears Tegra234 scratch valid bit, pin out, and stream ID.
    m.lastHostIntr = 0U;
    teardownPlaybackRoute(bus, route);
    assert((m.scratch0[3] & kNvScratchValid) == 0U);
    assert(m.lastHostIntr == 0x01U);
    assert(m.cvtStream == 0U);
    assert(m.pinCtl == 0U);
    assert(m.dipXmit == kDipXmitDisable);

    // No sink -> returns Status::NoSink cleanly with codec/pin diagnostics.
    m.sinkPresent = false;
    HdmiRoute missing = {};
    CodecDiag cdiag = {};
    assert(discoverHdmiCodec(bus, false, &missing, &cdiag) == Status::NoSink);
    assert(cdiag.vendorId == 0x10DE0031U && cdiag.afgNid == 1U);
    assert(cdiag.numCvts == 2U && cdiag.numPins == 2U && cdiag.pinEntries == 4U);
    assert(cdiag.pins[0].pinNid == 6U && cdiag.pins[0].devId == 0U && cdiag.pins[0].eldValid == 0U);
    stopCmdIo(bus);
}

void testBdlAndRingMath() {
    uint8_t bdl[kMaxBdlEntries * sizeof(BdlEntry)] = {};
    const DmaSegment seg = {0x100100800ULL, 10240U}; /* starts mid-4K page */
    uint32_t entries = 0U, total = 0U;
    assert(buildBdl4K(&seg, 1U, true, kBdlAlign4K, true, bdl, kMaxBdlEntries, &entries, &total) == Status::Ok);
    assert(entries == 3U); /* 2048 + 4096 + 4096 */
    assert(total == 10240U);
    assert(readLe32(bdl + 8) == 2048U);
    assert(readLe32(bdl + 12) == kBdlFlagIoc);
    assert(readLe32(bdl + 24) == 4096U);
    assert(readLe32(bdl + 40) == 4096U);

    // 32-bit-only controller rejects >4 GiB physical address.
    assert(buildBdl4K(&seg, 1U, false, kBdlAlign4K, true, bdl, kMaxBdlEntries, &entries, &total) == Status::Unsupported);

    // Exact 64 KiB DMA buffer produces 16 x 4 KiB entries.
    const DmaSegment full = {0x102000000ULL, ORIN_AUDIO_RING_BYTES};
    assert(buildBdl4K(&full, 1U, true, kBdlAlign4K, true, bdl, kMaxBdlEntries, &entries, &total) == Status::Ok);
    assert(entries == 16U && total == ORIN_AUDIO_RING_BYTES);

    // LPIB wrap-around math.
    assert(lpibAdvanceBytes(61440U, 2048U, 65536U) == 6144U);
    assert(lpibAdvanceBytes(1024U, 1024U, 65536U) == 0U);

    // DMA refill planning: steady state, wrap-around, already full, and late-wake overrun.
    {
        uint32_t startCur = 0U, frames = 0U;
        bool overrun = false;
        // Normal refill: 960 B consumed from 8192 B target ahead.
        assert(planDmaRefill(960U, 8192U, 65536U, 8192U, ORIN_AUDIO_RING_FRAMES,
                             &startCur, &frames, &overrun));
        assert(!overrun && startCur == 8192U && frames == 240U);
        // Wrap-around ahead (63488 -> 4096 = 6144 B ahead, need 2048 B = 512 frames).
        assert(planDmaRefill(63488U, 4096U, 65536U, 8192U, ORIN_AUDIO_RING_FRAMES,
                             &startCur, &frames, &overrun));
        assert(!overrun && startCur == 4096U && frames == 512U);
        // Already full (8192 B ahead).
        assert(planDmaRefill(0U, 8192U, 65536U, 8192U, ORIN_AUDIO_RING_FRAMES,
                             &startCur, &frames, &overrun));
        assert(!overrun && frames == 0U);
        // Late-wake overrun: HW LPIB overtook cursor (lpib=10242, cursor=8192 -> ahead=63486 > 32768).
        assert(planDmaRefill(10242U, 8192U, 65536U, 8192U, ORIN_AUDIO_RING_FRAMES,
                             &startCur, &frames, &overrun));
        assert(overrun && startCur == 10244U && frames == 2048U);
        // Invalid args rejected.
        assert(!planDmaRefill(0U, 0U, 0U, 8192U, ORIN_AUDIO_RING_FRAMES,
                              &startCur, &frames, &overrun));
        assert(!planDmaRefill(0U, 0U, 65536U, 8192U, 0U,
                              &startCur, &frames, &overrun));
    }

    // Ring copy clears consumed frames and wraps cleanly.
    std::vector<int16_t> ring(ORIN_AUDIO_RING_FRAMES * 2U, 0);
    std::vector<int16_t> dma(ORIN_AUDIO_RING_FRAMES * 2U, -1);
    ring[(ORIN_AUDIO_RING_FRAMES - 1U) * 2U] = 1234;
    ring[(ORIN_AUDIO_RING_FRAMES - 1U) * 2U + 1U] = -5678;
    ring[0] = 42;
    ring[1] = -43;
    copyAndClearRingFrames(ring.data(), ORIN_AUDIO_RING_FRAMES, ORIN_AUDIO_RING_FRAMES - 1U,
                           dma.data(), ORIN_AUDIO_RING_BYTES - 4U, ORIN_AUDIO_RING_BYTES, 2U, false);
    assert(dma[(ORIN_AUDIO_RING_FRAMES - 1U) * 2U] == 1234);
    assert(dma[(ORIN_AUDIO_RING_FRAMES - 1U) * 2U + 1U] == -5678);
    assert(dma[0] == 42 && dma[1] == -43);
    assert(ring[(ORIN_AUDIO_RING_FRAMES - 1U) * 2U] == 0 && ring[0] == 0);

    // Muted copy writes zeroes and still clears ring.
    ring[4] = 999;
    copyAndClearRingFrames(ring.data(), ORIN_AUDIO_RING_FRAMES, 2U, dma.data(), 8U,
                           ORIN_AUDIO_RING_BYTES, 1U, true);
    assert(dma[4] == 0 && dma[5] == 0 && ring[4] == 0);

    // 24 MHz / 48 kHz = exact 500.0 ticks/frame in 32.32 fixed point.
    assert(q32TicksPerFrame(24000000ULL, 48000U) == (500ULL << 32));
    // 31.25 MHz / 48 kHz = 651.041666... -> fractional part non-zero.
    const uint64_t q31 = q32TicksPerFrame(31250000ULL, 48000U);
    assert((q31 >> 32) == 651ULL && (q31 & 0xFFFFFFFFULL) > 0x0AA00000ULL);
}

} // namespace

int main() {
    testIpfsAndSdoQuirk();
    testSmmuBypass();
    testFormatAndVerbs();
    testCodecEldAndRouting();
    testBdlAndRingMath();
    printf("PASS: test_hda_audio (all 5 suites)\n");
    return 0;
}
