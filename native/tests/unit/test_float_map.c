/* TPIM FLOAT. Exercise every finite half, every code and both packed paths. */
#include <stdlib.h>
#include <string.h>
#include "mini_test.h"
#include "topos_image.h"
#include "image/half_map.h"

int32_t test_scalar_packed_to_codes(const void*, size_t, uint8_t, uint8_t, uint8_t,
                                    uint16_t*, uint16_t*, uint16_t*);

int32_t test_scalar_rgba_to_codes(const void*, size_t, uint8_t, uint8_t, uint8_t,
                                  uint16_t*, uint16_t*, uint16_t*, uint16_t*);

static void test_lut(uint8_t depth)
{
    const unsigned count = 1u << depth;
    const unsigned scale = count / 1024u;
    uint16_t codes[4096], decoded[4096], roundtrip[4096];
    for (unsigned i = 0; i < count; ++i) { codes[i] = (uint16_t)i; }
    MT_CHECK_EQ_I64(tc_image_float_codes_to_half(codes, count, depth, decoded), TC_OK);
    MT_CHECK_EQ_I64(tc_image_half_to_float_codes(decoded, count, depth, roundtrip), TC_OK);
    MT_CHECK(memcmp(codes, roundtrip, count * sizeof(*codes)) == 0);
    MT_CHECK_EQ_U64(decoded[0], 0xfbffu);
    MT_CHECK_EQ_U64(decoded[56u * scale], 0xbc00u); /* -1 */
    MT_CHECK_EQ_U64(decoded[161u * scale], 0u);
    MT_CHECK_EQ_U64(decoded[700u * scale], 0x3c00u); /* +1 */
    MT_CHECK_EQ_U64(decoded[784u * scale], 0x4000u); /* +2 */
    MT_CHECK_EQ_U64(decoded[801u * scale], 0x4100u); /* +2.5 */
    MT_CHECK_EQ_U64(decoded[842u * scale], 0x4400u); /* +4 */
    MT_CHECK_EQ_U64(decoded[888u * scale], 0x4800u); /* +8 */
    MT_CHECK_EQ_U64(decoded[918u * scale], 0x4c00u); /* +16 */
    MT_CHECK_EQ_U64(decoded[956u * scale], 0x5400u); /* +64 */
    MT_CHECK_EQ_U64(decoded[1019u * scale], 0x7800u); /* +32768 */
    MT_CHECK_EQ_U64(decoded[count - 1u], 0x7bffu);
    const uint16_t* original = tci_float_inverse_lut(depth, TC_IMG_IDSC_FLAG_ORIENTATION_NORMALIZED);
    MT_CHECK(memcmp(decoded, original, (784u * scale + 1u) * sizeof(*decoded)) == 0);
    MT_CHECK_EQ_U64(original[837u * scale], 0x4400u);
    MT_CHECK_EQ_U64(original[873u * scale], 0x4800u);
    MT_CHECK_EQ_U64(original[938u * scale], 0x5400u);
    MT_CHECK_EQ_U64(original[count - 1u], 0x7bffu);
    MT_CHECK_EQ_I64(tc_image_float_planes_to_half_ex(codes, decoded, roundtrip, count, depth, 4u),
                    TC_ERR_INVALID_ARGUMENT);
    for (unsigned i = 1; i < count; ++i) {
        MT_CHECK(tci_half_to_code(decoded[i - 1u]) < tci_half_to_code(decoded[i]));
    }
    MT_CHECK_EQ_I64(tc_image_float_codes_to_half(codes, count, depth, codes), TC_OK);
    MT_CHECK(memcmp(codes, decoded, count * sizeof(*codes)) == 0);

    /* Finite input in increasing numeric order, including both signed zeros. */
    static uint16_t all[2u * 0x7c00u];
    const size_t n = sizeof(all) / sizeof(*all);
    for (unsigned i = 0; i < 0x7c00u; ++i) {
        all[i] = (uint16_t)(0xfbffu - i);
        all[i + 0x7c00u] = (uint16_t)i;
    }
    MT_CHECK_EQ_I64(tc_image_half_to_float_codes(all, n, depth, all), TC_OK);
    MT_CHECK_EQ_U64(all[0], 0u);
    MT_CHECK_EQ_U64(all[0x7bffu], all[0x7c00u]);
    MT_CHECK_EQ_U64(all[n - 1u], count - 1u);
    for (size_t i = 1; i < n; ++i) {
        MT_CHECK(all[i] >= all[i - 1u] && all[i] <= all[i - 1u] + 1u);
    }
    for (unsigned i = 0x7c00u; i <= 0x7fffu; ++i) {
        uint16_t bad = (uint16_t)i;
        MT_CHECK_EQ_I64(tc_image_half_to_float_codes(&bad, 1, depth, &bad), TC_ERR_INVALID_ARGUMENT);
        bad = (uint16_t)(i | 0x8000u);
        MT_CHECK_EQ_I64(tc_image_half_to_float_codes(&bad, 1, depth, &bad), TC_ERR_INVALID_ARGUMENT);
    }
    uint16_t bad = (uint16_t)count;
    MT_CHECK_EQ_I64(tc_image_float_codes_to_half(&bad, 1, depth, &bad), TC_ERR_INVALID_ARGUMENT);
}

static void test_packed(uint8_t depth)
{
    /* Cross thread, 256-pixel tile and 8-lane boundaries with a non-aligned tail. */
    enum { N = 262157 };
    static float rgb[3 * N];
    static uint16_t half[3 * N], ref[3 * N], planes[3][N], scalar[3][N];
    for (unsigned i = 0; i < 3 * N; ++i) {
        uint32_t bits = (uint32_t)mt_rand_u64();
        /* Uniform mantissa coverage through subnormals, negative and HDR values. */
        bits = (bits & 0x807fffffu) | ((101u + i % 41u) << 23);
        memcpy(&rgb[i], &bits, sizeof(bits));
        half[i] = tci_f32_to_half((const uint8_t*)&rgb[i]);
    }
    MT_CHECK_EQ_I64(tc_image_half_to_float_codes(half, 3 * N, depth, ref), TC_OK);
    for (uint8_t bgr = 0; bgr <= 1; ++bgr) {
        MT_CHECK_EQ_I64(test_scalar_packed_to_codes(rgb, N, 4u, bgr, depth,
                                                   scalar[0], scalar[1], scalar[2]), TC_OK);
        for (uint8_t bytes = 2; bytes <= 4; bytes += 2) {
            const void* src = bytes == 2 ? (const void*)half : (const void*)rgb;
            MT_CHECK_EQ_I64(tc_image_packed_to_float_codes(src, N, bytes, bgr, depth,
                                                           planes[0], planes[1], planes[2]), TC_OK);
            MT_CHECK(memcmp(planes, scalar, sizeof(planes)) == 0);
        }
        for (unsigned i = 0; i < N; ++i) {
            if (planes[0][i] != ref[3*i + 1] || planes[1][i] != ref[3*i + (bgr ? 0 : 2)] ||
                planes[2][i] != ref[3*i + (bgr ? 2 : 0)]) {
                MT_CHECK(0 && "packed GBR order or rounding mismatch");
                break;
            }
        }
    }
    half[3*N - 1] = 0xfc00u;
    MT_CHECK_EQ_I64(tc_image_packed_to_float_codes(half, N, 2, 0, depth, planes[0],
                                                 planes[1], planes[2]), TC_ERR_INVALID_ARGUMENT);
    rgb[0] = 65536.0f;
    MT_CHECK_EQ_I64(tc_image_packed_to_float_codes(rgb, N, 4, 1, depth, planes[0],
                                                 planes[1], planes[2]), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(test_scalar_packed_to_codes(rgb, N, 4, 1, depth, scalar[0],
                                              scalar[1], scalar[2]), TC_ERR_INVALID_ARGUMENT);
}

static void test_rgba(uint8_t depth)
{
    enum { N = 262157 };
    static float rgb[4 * N];
    static uint16_t half[4 * N], planes[4][N], ref[4][N];
    for (unsigned i = 0; i < N; ++i) {
        rgb[4*i] = (float)i / N;
        rgb[4*i+1] = -0.25f;
        rgb[4*i+2] = 16.f;
        rgb[4*i+3] = i % 3u ? (float)i / N : -0.f;
    }
    for (unsigned i = 0; i < 4 * N; ++i) {
        half[i] = tci_f32_to_half((const uint8_t*)&rgb[i]);
    }
    for (uint8_t bgr = 0; bgr <= 1; ++bgr) {
        MT_CHECK_EQ_I64(test_scalar_rgba_to_codes(rgb, N, 4, bgr, depth,
                          ref[0], ref[1], ref[2], ref[3]), TC_OK);
        for (uint8_t bytes = 2; bytes <= 4; bytes += 2) {
            const void* src = bytes == 2 ? (const void*)half : (const void*)rgb;
            MT_CHECK_EQ_I64(tc_image_rgba_to_float_codes(src, N, bytes, bgr, depth,
                              planes[0], planes[1], planes[2], planes[3]), TC_OK);
            MT_CHECK(memcmp(planes, ref, sizeof(planes)) == 0);
        }
        MT_CHECK_EQ_I64(tc_image_float_planes_to_half(planes[0], planes[1], planes[2], N,
                                                      depth), TC_OK);
        for (unsigned p = 0; p < 3u; ++p) {
            MT_CHECK_EQ_I64(tc_image_float_codes_to_half(ref[p], N, depth, ref[p]), TC_OK);
            MT_CHECK(memcmp(planes[p], ref[p], sizeof(ref[p])) == 0);
        }
        for (unsigned i = 0; i < N; ++i) {
            if (planes[3][i] != half[4*i+3]) {
                MT_CHECK(0 && "alpha changed");
                break;
            }
        }
    }
    const uint32_t bad[] = {0x80000001u, 0x3f800001u, 0x7fc00000u, 0x7f800000u};
    for (unsigned j = 0; j < sizeof(bad)/sizeof(*bad); ++j) {
        memcpy(&rgb[4*N-1], &bad[j], sizeof(float));
        MT_CHECK_EQ_I64(tc_image_rgba_to_float_codes(rgb, N, 4, 0, depth, planes[0],
                           planes[1], planes[2], planes[3]), TC_ERR_INVALID_ARGUMENT);
    }
    MT_CHECK_EQ_I64(tc_image_rgba_to_float_codes(half, SIZE_MAX, 2, 0, depth, planes[0],
                       planes[1], planes[2], planes[3]), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_rgba_to_float_codes(half, N, 2, 0, depth, planes[0],
                       planes[1], planes[2], NULL), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_float_planes_to_half(planes[0], NULL, planes[2], N, depth),
                    TC_ERR_INVALID_ARGUMENT);
}

static void test_sdr_bgr(void)
{
    const uint16_t g[] = {0x3800u, 0x8000u}, b[] = {0x4000u, 0x0000u};
    uint16_t r[] = {0xbc00u, 0x3c00u};
    uint8_t narrow[6] = {0};
    uint16_t wide[6] = {0}, peak = 0;
    const uint16_t reference[] = {65535u, 32768u, 0u, 0u, 0u, 65535u};
    MT_CHECK_EQ_I64(tc_image_half_to_sdr_bgr(g, b, r, 2u, 16u, wide, &peak), TC_OK);
    MT_CHECK(memcmp(reference, wide, sizeof(wide)) == 0);
    MT_CHECK_EQ_U64(peak, 0x4000u);
    MT_CHECK_EQ_I64(tc_image_half_to_sdr_bgr(g, b, r, 2u, 8u, narrow, &peak), TC_OK);
    MT_CHECK_EQ_U64(narrow[0], 255u);
    MT_CHECK_EQ_U64(narrow[1], 128u);
    MT_CHECK_EQ_U64(narrow[2], 0u);
    MT_CHECK_EQ_I64(tc_image_half_to_sdr_bgr(r, r, r, 1u, 8u, narrow, &peak), TC_OK);
    MT_CHECK_EQ_U64(peak, 0u);
    r[1] = 0xfc00u;
    MT_CHECK_EQ_I64(tc_image_half_to_sdr_bgr(g, b, r, 2u, 16u, wide, &peak), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_half_to_sdr_bgr(g, b, r, 1u, 10u, wide, &peak), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_half_to_sdr_bgr(g, b, r, SIZE_MAX, 8u, narrow, &peak), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_half_to_sdr_bgr(g, b, r, 1u, 16u, wide, NULL), TC_ERR_INVALID_ARGUMENT);
}

int main(void)
{
    test_sdr_bgr();
    test_lut(10u);
    test_lut(12u);
    test_packed(10u);
    test_packed(12u);
    test_rgba(10u);
    test_rgba(12u);
    uint16_t in[3] = {0}, out[3] = {0};
    MT_CHECK_EQ_I64(tc_image_half_to_float_codes(in, 1, 16, out), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_float_codes_to_half(in, 1, 8, out), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_float_codes_to_half(in, 1, 10, NULL), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_half_to_float_codes(NULL, 1, 12, out), TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_packed_to_float_codes(in, 1, 3, 0, 10, out, out+1, out+2),
                    TC_ERR_INVALID_ARGUMENT);
    MT_CHECK_EQ_I64(tc_image_packed_to_float_codes(in, SIZE_MAX, 4, 0, 12, out, out+1, out+2),
                    TC_ERR_INVALID_ARGUMENT);
    return MT_MAIN_RETURN();
}
