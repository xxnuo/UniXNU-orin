// Host unit tests for OrinFairPlayIdentity.h.
#include <cassert>
#include <cstdio>
#include <cstring>
#include "OrinFairPlayIdentity.h"

int main() {
    assert(orin_fp_key_wanted("serial-number") == 1);
    assert(orin_fp_key_wanted("mlb-serial-number") == 1);
    assert(orin_fp_key_wanted("unique-device-id") == 1);
    assert(orin_fp_key_wanted("product-id") == 1);
    assert(orin_fp_key_wanted("model") == 0);
    assert(orin_fp_key_wanted(nullptr) == 0);

    // Public serial/MLB gating
    assert(orin_fp_public_serial("serial-number", 1, 1) == 1);
    assert(orin_fp_public_serial("serial-number", 0, 1) == 0);
    assert(orin_fp_public_serial("serial-number", 1, 0) == 0);
    assert(orin_fp_public_mlb("mlb-serial-number", 1, 1) == 1);
    assert(orin_fp_public_mlb("mlb-serial-number", 0, 1) == 0);
    assert(orin_fp_public_mlb("unique-device-id", 1, 1) == 0);

    // FairPlayIOKit-only answers
    const char fp[] = "com.apple.driver.FairPlayIOKit";
    const char other[] = "com.apple.driver.AppleARMPlatform";
    assert(orin_fp_answer_for("serial-number", 1, fp, sizeof(fp)) == ORIN_FP_SERIAL);
    assert(orin_fp_answer_for("serial-number", 0, fp, sizeof(fp)) == ORIN_FP_NONE);
    assert(orin_fp_answer_for("mlb-serial-number", 1, fp, sizeof(fp)) == ORIN_FP_MLB);
    assert(orin_fp_answer_for("unique-device-id", 0, fp, sizeof(fp)) == ORIN_FP_DEVICE_ID);
    assert(orin_fp_answer_for("product-id", 0, fp, sizeof(fp)) == ORIN_FP_PRODUCT_ID);
    assert(orin_fp_answer_for("product-id", 0, other, sizeof(other)) == ORIN_FP_NONE);

    // Digest formatting & zero-padding
    uint8_t digest[32];
    for (unsigned i = 0; i < 32; ++i) digest[i] = static_cast<uint8_t>(i * 7 + 3);
    uint8_t serial[ORIN_FP_SERIAL_BYTES];
    uint8_t mlb[ORIN_FP_MLB_BYTES];
    uint8_t devid[ORIN_FP_DEVICE_ID_BYTES];
    orin_fp_serial_from_digest(digest, serial);
    orin_fp_mlb_from_digest(digest, mlb);
    orin_fp_device_id_from_digest(digest, devid);

    for (unsigned i = 0; i < ORIN_FP_SERIAL_CHARS; ++i) {
        assert(serial[i] != 0 && serial[i] != 'I' && serial[i] != 'O');
        assert(strchr(orin_fp_serial_alphabet, static_cast<char>(serial[i])) != nullptr);
    }
    for (unsigned i = ORIN_FP_SERIAL_CHARS; i < ORIN_FP_SERIAL_BYTES; ++i) assert(serial[i] == 0);
    for (unsigned i = 0; i < ORIN_FP_MLB_CHARS; ++i) {
        assert(mlb[i] != 0 && mlb[i] != 'I' && mlb[i] != 'O');
        assert(strchr(orin_fp_serial_alphabet, static_cast<char>(mlb[i])) != nullptr);
    }
    for (unsigned i = ORIN_FP_MLB_CHARS; i < ORIN_FP_MLB_BYTES; ++i) assert(mlb[i] == 0);
    assert(memcmp(devid, digest, ORIN_FP_DEVICE_ID_BYTES) == 0);

    std::printf("test_fairplay_identity: PASS (serial=%.10s mlb=%.17s)\n",
                reinterpret_cast<const char *>(serial),
                reinterpret_cast<const char *>(mlb));
    return 0;
}
