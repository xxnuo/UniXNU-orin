// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure logic for OrinFairPlayIdentity.cpp (ported from UniXNU-sheng/package/FairPlayIdentity.h):
// answers FairPlayIOKit's and IOPlatformExpertDevice's by-name device-tree lookups using
// deterministic SHA-256(label || /chosen unique-chip-id).
#ifndef ORIN_FAIRPLAY_IDENTITY_H
#define ORIN_FAIRPLAY_IDENTITY_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    ORIN_FP_SERIAL_BYTES = 32,     // Mac serial-number: 10 chars, zero-padded to 32 bytes
    ORIN_FP_SERIAL_CHARS = 10,
    ORIN_FP_MLB_BYTES = 32,        // Mac mlb-serial-number: 17-char MLB, zero-padded to 32 bytes
    ORIN_FP_MLB_CHARS = 17,
    ORIN_FP_DEVICE_ID_BYTES = 16,  // Mac /chosen unique-device-id
    ORIN_FP_PRODUCT_ID_BYTES = 20, // /product product-id: FairPlayIOKit::GetProductID requires 20 bytes
};

enum orin_fp_answer {
    ORIN_FP_NONE = 0,
    ORIN_FP_SERIAL = 1,
    ORIN_FP_DEVICE_ID = 2,
    ORIN_FP_PRODUCT_ID = 3,
    ORIN_FP_MLB = 4,
};

static const char orin_fp_bundle[] = "com.apple.driver.FairPlayIOKit";
static const char orin_fp_serial_label[] = "UniXNU FairPlay serial-number";
static const char orin_fp_mlb_label[] = "UniXNU FairPlay mlb-serial-number";
static const char orin_fp_device_id_label[] = "UniXNU FairPlay unique-device-id";
// K114cAP product-id (DeviceTree.k114cap) for Mac17,11. Kept out of the static ADT so
// MobileGestalt does not enable XDR HDR paths; answered strictly to FairPlayIOKit only.
static const uint8_t orin_fp_product_id[ORIN_FP_PRODUCT_ID_BYTES] = {
    0xd7, 0xd8, 0xc5, 0x29, 0xda, 0x92, 0xe0, 0x37, 0xb5, 0xc4,
    0xef, 0x4d, 0x7b, 0x51, 0x76, 0x5b, 0x65, 0x7f, 0x1d, 0xe5,
};
// 0-9 and A-Z without I and O.
static const char orin_fp_serial_alphabet[] = "0123456789ABCDEFGHJKLMNPQRSTUVWXYZ";

static inline int orin_fp_key_wanted(const char *key)
{
    return key && (!strcmp(key, "serial-number") || !strcmp(key, "mlb-serial-number") ||
                   !strcmp(key, "unique-device-id") || !strcmp(key, "product-id"));
}

static inline int orin_fp_public_serial(const char *key, int entry_is_root, int platform_serial_enabled)
{
    return platform_serial_enabled != 0 && entry_is_root != 0 && key && !strcmp(key, "serial-number");
}

static inline int orin_fp_public_mlb(const char *key, int entry_is_root, int platform_serial_enabled)
{
    return platform_serial_enabled != 0 && entry_is_root != 0 && key && !strcmp(key, "mlb-serial-number");
}

static inline enum orin_fp_answer orin_fp_answer_for(const char *key, int entry_is_root, const char *bundle,
                                                     size_t capacity)
{
    if (!key || !bundle) {
        return ORIN_FP_NONE;
    }
    const size_t want = sizeof(orin_fp_bundle) - 1;
    size_t length = 0;
    while (length < capacity && bundle[length]) {
        ++length;
    }
    if (length != want || length == capacity || memcmp(bundle, orin_fp_bundle, want) != 0) {
        return ORIN_FP_NONE;
    }
    if (!strcmp(key, "serial-number")) {
        return entry_is_root ? ORIN_FP_SERIAL : ORIN_FP_NONE;
    }
    if (!strcmp(key, "mlb-serial-number")) {
        return entry_is_root ? ORIN_FP_MLB : ORIN_FP_NONE;
    }
    if (!strcmp(key, "unique-device-id")) {
        return ORIN_FP_DEVICE_ID;
    }
    if (!strcmp(key, "product-id")) {
        return ORIN_FP_PRODUCT_ID;
    }
    return ORIN_FP_NONE;
}

static inline void orin_fp_serial_from_digest(const uint8_t digest[32], uint8_t out[ORIN_FP_SERIAL_BYTES])
{
    memset(out, 0, ORIN_FP_SERIAL_BYTES);
    for (unsigned i = 0; i < ORIN_FP_SERIAL_CHARS; ++i) {
        out[i] = (uint8_t)orin_fp_serial_alphabet[digest[i] % (sizeof(orin_fp_serial_alphabet) - 1)];
    }
}

static inline void orin_fp_mlb_from_digest(const uint8_t digest[32], uint8_t out[ORIN_FP_MLB_BYTES])
{
    memset(out, 0, ORIN_FP_MLB_BYTES);
    for (unsigned i = 0; i < ORIN_FP_MLB_CHARS; ++i) {
        out[i] = (uint8_t)orin_fp_serial_alphabet[digest[i] % (sizeof(orin_fp_serial_alphabet) - 1)];
    }
}

static inline void orin_fp_device_id_from_digest(const uint8_t digest[32], uint8_t out[ORIN_FP_DEVICE_ID_BYTES])
{
    memcpy(out, digest, ORIN_FP_DEVICE_ID_BYTES);
}

#endif
