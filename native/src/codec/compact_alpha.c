/* Lossless coverage. Each band starts without history. Identical rows
 * require one run token. Mixed rows use groups of up to 32 samples, always
 * multiples of eight, so even the packed deltas end at byte boundaries. */
#include "compact_alpha.h"
#include "../common/endian.h"
#include <string.h>

enum { ROW_MIXED = 128, ROW_FLAT = 129, GROUP_COPY = 0, GROUP_FLAT = 17, GROUP_MASK = 18,
       GROUP_HALF = 19 };

static unsigned bit_width(unsigned value)
{
    unsigned n = 0;
    while (value) { ++n; value >>= 1; }
    return n;
}

/* Residuals use modular arithmetic. Predict the vertical difference from
 * its left neighbour, including across group boundaries. */
static uint8_t* write_group(uint8_t* p, const uint16_t* row, const uint16_t* prev,
                            unsigned x, unsigned n)
{
    if (prev && memcmp(row + x, prev + x, n * sizeof(*row)) == 0) {
        *p++ = GROUP_COPY;
        return p;
    }
    unsigned different = 0, nonbinary = 0;
    for (unsigned j = 0; j < n; ++j) {
        unsigned v = row[x + j];
        different |= v ^ row[x];
        nonbinary |= (unsigned)(v != 0 && v != 0x3c00u);
    }
    if (!different) {
        *p++ = GROUP_FLAT;
        tc_store_be16(p, row[x]);
        return p + 2;
    }
    if (!nonbinary) {
        *p++ = GROUP_MASK;
        for (unsigned i = 0; i < n; i += 8) {
            unsigned bits = 0;
            for (unsigned j = 0; j < 8; ++j) {
                bits |= (unsigned)(row[x + i + j] != 0) << j;
            }
            *p++ = (uint8_t)bits;
        }
        return p;
    }
    uint16_t values[32];
    unsigned used = 0;
    unsigned last = x ? (unsigned)row[x - 1] - (prev ? prev[x - 1] : 0u) : 0u;
    for (unsigned i = 0; i < n; ++i) {
        unsigned d = (unsigned)row[x + i] - (prev ? prev[x + i] : 0u);
        unsigned v = (d - last) & 65535u;
        last = d;
        values[i] = (uint16_t)((v << 1) ^ (0u - (v >> 15)));
        used |= values[i];
    }
    unsigned width = used ? bit_width(used) : 1u;
    /* Uncorrelated mattes: most half samples lie in [1/8,1). Pack
     * two 12-bit tokens in three bytes, preserving all ten mantissa bits.
     * Only use this representation if its exception bytes also fit. */
    if (width > 12u) {
        unsigned escapes = 0;
        for (unsigned i = 0; i < n; ++i) {
            escapes += (unsigned)row[x+i] - 0x3000u >= 0xc00u;
        }
        if (escapes <= (width - 12u) * (n / 8u)) {
            *p++ = GROUP_HALF;
            uint8_t* extra = p + 3u * n / 2u;
            for (unsigned i = 0; i < n; i += 2) {
                unsigned pair = 0;
                for (unsigned j = 0; j < 2; ++j) {
                    unsigned v = row[x+i+j], token = v - 0x3000u;
                    if (token >= 0xc00u) {
                        *extra++ = (uint8_t)(v >> 10);
                        token = 0xc00u | (v & 1023u);
                    }
                    pair |= token << (j * 12u);
                }
                *p++ = (uint8_t)pair;
                *p++ = (uint8_t)(pair >> 8);
                *p++ = (uint8_t)(pair >> 16);
            }
            return extra;
        }
    }
    *p++ = (uint8_t)width;
    unsigned bits = 0, count = 0;
    for (unsigned i = 0; i < n; ++i) {
        bits |= (unsigned)values[i] << count;
        count += width;
        while (count >= 8) {
            *p++ = (uint8_t)bits;
            bits >>= 8;
            count -= 8;
        }
    }
    return p;
}

int32_t tc_compact_alpha_encode(tc_bitwriter* bw, const uint16_t* src, uint32_t width,
                                uint32_t rows, uint8_t* scratch)
{
    /* Worst case: two bytes per value plus one tag per >=8 values
     * and one row tag. This fits in the int32 residual buffer. */
    uint8_t* p = scratch;
    const uint16_t* prev = NULL;
    uint8_t* repeat = NULL;
    for (unsigned y = 0; y < rows; ++y) {
        const uint16_t* row = src + (size_t)y * width;
        if (prev && memcmp(row, prev, width * sizeof(*row)) == 0) {
            if (repeat && *repeat < 127u) { ++*repeat; }
            else { repeat = p; *p++ = 0; }
            continue;
        }
        repeat = NULL;
        unsigned different = 0;
        for (unsigned x = 0; x < width; ++x) { different |= (unsigned)(row[x] ^ row[0]); }
        if (!different) {
            *p++ = ROW_FLAT;
            tc_store_be16(p, row[0]);
            p += 2;
        } else {
            *p++ = ROW_MIXED;
            for (unsigned x = 0; x < width; x += 32u) {
                unsigned n = width - x < 32u ? width - x : 32u;
                p = write_group(p, row, prev, x, n);
            }
        }
        prev = row;
    }
    return tc_bitwriter_put_bytes(bw, scratch, (size_t)(p - scratch));
}

static const uint8_t* read_group(const uint8_t* p, const uint8_t* end, uint16_t* row,
                                 const uint16_t* prev, unsigned x, unsigned n)
{
    if (p == end) { return NULL; }
    unsigned tag = *p++;
    size_t left = (size_t)(end - p);
    if (tag == GROUP_COPY) {
        if (!prev) { return NULL; }
        memcpy(row + x, prev + x, n * sizeof(*row));
    } else if (tag == GROUP_FLAT) {
        if (left < 2u) { return NULL; }
        uint16_t a = tc_load_be16(p);
        for (unsigned i = 0; i < n; ++i) { row[x + i] = a; }
        p += 2;
    } else if (tag == GROUP_HALF) {
        if (left < 3u * n / 2u) { return NULL; }
        const uint8_t* extra = p + 3u * n / 2u;
        for (unsigned i = 0; i < n; i += 2) {
            unsigned pair = p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16);
            p += 3;
            for (unsigned j = 0; j < 2; ++j) {
                unsigned token = pair & 4095u;
                pair >>= 12;
                unsigned v = 0x3000u + token;
                if (token >= 0xc00u) {
                    if (extra == end || *extra > 63u) { return NULL; }
                    v = ((unsigned)*extra++ << 10) | (token & 1023u);
                }
                row[x+i+j] = (uint16_t)v;
            }
        }
        p = extra;
    } else if (tag == GROUP_MASK) {
        if (left < n / 8u) { return NULL; }
        for (unsigned i = 0; i < n; ++i) {
            row[x + i] = (uint16_t)(((p[i / 8u] >> (i % 8u)) & 1u) * 0x3c00u);
        }
        p += n / 8u;
    } else {
        if (tag > 16u || left < tag * (n / 8u)) { return NULL; }
        unsigned last = x ? (unsigned)row[x - 1] - (prev ? prev[x - 1] : 0u) : 0u;
        const unsigned mask = (1u << tag) - 1u;
        unsigned bits = 0, count = 0;
        for (unsigned i = 0; i < n; ++i) {
            while (count < tag) {
                bits |= (unsigned)*p++ << count;
                count += 8;
            }
            unsigned v = bits & mask;
            bits >>= tag;
            count -= tag;
            last += (v >> 1) ^ (0u - (v & 1u));
            row[x + i] = (uint16_t)(last + (prev ? prev[x + i] : 0u));
        }
    }
    return p;
}

int32_t tc_compact_alpha_decode(const uint8_t* src, const topos_slice_header* slice,
                                const topos_frame_header* fh, uint16_t* prev, uint16_t* cur,
                                uint16_t* dst, size_t stride, uint32_t dst_w, uint32_t dst_h)
{
    const uint8_t* p = src;
    const uint8_t* end = src + slice->slice_payload_size;
    const unsigned width = fh->plane_coded_w[3];
    const unsigned rows = slice->block_h * 8u;
    const unsigned w = fh->plane_visible_w[3], h = fh->plane_visible_h[3];
    unsigned repeat = 0;
    for (unsigned y = 0; y < rows; ++y) {
        if (!repeat) {
            if (p == end) { return TC_ERR_MALFORMED; }
            unsigned tag = *p++;
            if (tag < ROW_MIXED) {
                repeat = tag + 1u;
                if (!y || repeat > rows - y) { return TC_ERR_MALFORMED; }
            } else if (tag == ROW_FLAT) {
                if (end - p < 2) { return TC_ERR_MALFORMED; }
                const uint16_t a = tc_load_be16(p);
                p += 2;
                for (unsigned i = 0; i < width; ++i) { cur[i] = a; }
            } else if (tag == ROW_MIXED) {
                for (unsigned x = 0; x < width; x += 32u) {
                    unsigned n = width - x < 32u ? width - x : 32u;
                    p = read_group(p, end, cur, y ? prev : NULL, x, n);
                    if (!p) { return TC_ERR_MALFORMED; }
                }
            } else { return TC_ERR_MALFORMED; }
        }
        if (repeat) { --repeat; }
        else { uint16_t* tmp = prev; prev = cur; cur = tmp; }
        unsigned sy = slice->block_y0 * 8u + y;
        if (sy >= h) { continue; }
        unsigned dy = (unsigned)(((uint64_t)sy * dst_h + h - 1u) / h);
        if (dy >= dst_h || (uint64_t)dy * h / dst_h != sy) { continue; }
        uint16_t* out = dst + (size_t)dy * stride;
        if (dst_w == w) { memcpy(out, prev, w * sizeof(*out)); }
        else {
            for (unsigned x = 0; x < dst_w; ++x) { out[x] = prev[(uint64_t)x * w / dst_w]; }
        }
    }
    return p == end ? TC_OK : TC_ERR_MALFORMED;
}
