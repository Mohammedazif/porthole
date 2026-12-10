#include "usb/sample.h"

#include <string.h>

static int start_code_len(const uint8_t *p, size_t n)
{
    if (n >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1)
        return 4;
    if (n >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1)
        return 3;
    return 0;
}

size_t ph_usb_to_annexb(const uint8_t *src, size_t len, uint8_t *dst, size_t cap)
{
    size_t off = 0;

    if (!src || !dst || !len || cap < len)
        return 0;
    /* A length such as 0x000001c3 shares the three-byte start prefix. Check
     * complete length-prefixed framing before falling back to Annex-B. */
    while (len - off >= 4) {
        uint32_t n = ((uint32_t)src[off] << 24) | ((uint32_t)src[off + 1] << 16) |
                     ((uint32_t)src[off + 2] << 8) | (uint32_t)src[off + 3];
        if (n == 0 || (size_t)n > len - off - 4)
            break;
        off += 4 + (size_t)n;
    }
    if (off != len && !start_code_len(src, len))
        return 0;
    memmove(dst, src, len);
    if (off == len) {
        for (off = 0; off < len;) {
            uint32_t n = ((uint32_t)dst[off] << 24) | ((uint32_t)dst[off + 1] << 16) |
                         ((uint32_t)dst[off + 2] << 8) | (uint32_t)dst[off + 3];
            dst[off] = dst[off + 1] = dst[off + 2] = 0;
            dst[off + 3] = 1;
            off += 4 + (size_t)n;
        }
    }
    return len;
}

static bool nal_is_key(uint8_t nal)
{
    unsigned avc = nal & 0x1Fu;
    unsigned hevc = (nal >> 1) & 0x3Fu;
    bool avc_known = (avc >= 1 && avc <= 5) || avc == 7 || avc == 8;

    if (avc == 5 || avc == 7)
        return true;
    if (hevc == 19 || hevc == 20)
        return true;
    /* VPS shares a first byte with some H.264 slices, so require a non-H.264 header. */
    return hevc == 32 && !avc_known;
}

bool ph_usb_annexb_keyframe(const uint8_t *data, size_t len)
{
    size_t i = 0;

    if (!data)
        return false;
    while (i + 3 < len) {
        int start = start_code_len(data + i, len - i);
        if (!start) {
            i++;
            continue;
        }
        if (i + (size_t)start < len && nal_is_key(data[i + (size_t)start]))
            return true;
        i += (size_t)start + 1;
    }
    return false;
}
