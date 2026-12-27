/* half_map —— HALF 样本域公共 ABI 承载（tc_image_half_to_codes / codes_to_half）。
 *
 * 映射定义与冻结依据见 half_map.h / spec §15；本 TU 只做参数校验与批量循环
 * （标量规范在头文件 inline，批量与单元素逐位一致由单测钉死）。
 */
#include "image/half_map.h"

#include "common/error.h"
#include "topos_codec.h"
#include "topos_image.h"

#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#define TCI_PACK_SSE2 1
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#define TCI_PACK_NEON 1
#endif

#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__)) && !defined(_MSC_VER)
#include <cpuid.h>
#include <immintrin.h>
#define TCI_F16C 1
#else
#define TCI_F16C 0
#endif

int32_t tc_image_half_to_codes(const uint16_t* half, size_t n, uint16_t* codes)
{
    if (half == NULL || codes == NULL) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "half_to_codes: null arg");
        return TC_ERR_INVALID_ARGUMENT;
    }
    tci_half_map_plane(half, n, codes);
    return TC_OK;
}

int32_t tc_image_codes_to_half(const uint16_t* codes, size_t n, uint16_t* half)
{
    if (codes == NULL || half == NULL) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "codes_to_half: null arg");
        return TC_ERR_INVALID_ARGUMENT;
    }
    tci_code_unmap_plane(codes, n, half);
    return TC_OK;
}

void tci_half_map_plane(const uint16_t* src, size_t n, uint16_t* dst)
{
    for (size_t i = 0; i < n; ++i) {
        dst[i] = tci_half_to_code(src[i]);
    }
}

#if defined(TCI_PACK_SSE2)
static inline __m128i codes_to_half_sse2(__m128i codes)
{
    const __m128i zero = _mm_setzero_si128();
    /* A set sign bit identifies positively signed HALF values. For a
       negatively signed HALF value, negating the code supplies the sign bit. */
    const __m128i positive = _mm_cmpgt_epi16(zero, codes);
    return _mm_or_si128(
        _mm_or_si128(_mm_and_si128(positive, _mm_and_si128(codes, _mm_set1_epi16(0x7FFF))),
                     _mm_andnot_si128(positive, _mm_sub_epi16(zero, codes))),
        _mm_cmpeq_epi16(codes, zero));  /* Reserved code 0 maps to 0xFFFF. */
}
#elif defined(TCI_PACK_NEON)
static inline uint16x8_t codes_to_half_neon(uint16x8_t codes)
{
    const uint16x8_t zero = vdupq_n_u16(0);
    const uint16x8_t positive = vcgeq_u16(codes, vdupq_n_u16(0x8000u));
    return vorrq_u16(vbslq_u16(positive, vandq_u16(codes, vdupq_n_u16(0x7FFFu)),
                             vsubq_u16(zero, codes)), vceqq_u16(codes, zero));
}
#endif

void tci_code_unmap_plane(const uint16_t* src, size_t n, uint16_t* dst)
{
    size_t i = 0;
    /* Load a complete vector before storing, including the in-place case.
     * This is the same unsigned 16-bit map as RGBA packing, after IDCT. */
#if defined(TCI_PACK_SSE2) && !defined(TCI_DISABLE_UNMAP_SIMD)
    for (; n - i >= 8u; i += 8u) {
        const __m128i codes = _mm_loadu_si128((const __m128i*)(src + i));
        _mm_storeu_si128((__m128i*)(dst + i), codes_to_half_sse2(codes));
    }
#elif defined(TCI_PACK_NEON) && !defined(TCI_DISABLE_UNMAP_SIMD)
    for (; n - i >= 8u; i += 8u) {
        vst1q_u16(dst + i, codes_to_half_neon(vld1q_u16(src + i)));
    }
#endif
    for (; i < n; ++i) {
        dst[i] = tci_code_to_half(src[i]);
    }
}

#if TCI_F16C
static int has_f16c(void)
{
    unsigned int eax, ebx, ecx, edx;
    return __builtin_cpu_supports("avx") &&
           __get_cpuid(1, &eax, &ebx, &ecx, &edx) && (ecx & bit_F16C) != 0u;
}

__attribute__((target("avx,f16c")))
static size_t rgba32_to_codes_f16c(const float* src, size_t n, uint16_t* first,
                                   uint16_t* g, uint16_t* third, uint16_t* a)
{
    size_t i = 0;
    for (; i + 1 < n; i += 2, src += 8) {
        uint16_t half[8];
        const __m256 pixels = _mm256_loadu_ps(src);
        if (_mm256_movemask_ps(_mm256_cmp_ps(pixels, pixels, _CMP_UNORD_Q)) != 0) {
            /* F16C quiets signaling NaNs; the scalar mapping preserves their payload. */
            for (size_t j = 0; j < 8; ++j) {
                half[j] = tci_f32_to_half((const uint8_t*)(src + j));
            }
        } else {
            _mm_storeu_si128((__m128i*)(void*)half,
                             _mm256_cvtps_ph(pixels, _MM_FROUND_TO_NEAREST_INT));
        }
        first[i] = tci_half_to_code(half[0]);
        g[i] = tci_half_to_code(half[1]);
        third[i] = tci_half_to_code(half[2]);
        first[i + 1] = tci_half_to_code(half[4]);
        g[i + 1] = tci_half_to_code(half[5]);
        third[i + 1] = tci_half_to_code(half[6]);
        if (a != NULL) {
            a[i] = tci_half_to_code(half[3]);
            a[i + 1] = tci_half_to_code(half[7]);
        }
    }
    return i;
}

#ifndef TCI_DISABLE_RGB_F16C
/* Eight adjacent triplets in three loads. Preserve NaN payload rules by
 * returning to the existing scalar tail on the first unordered input. */
__attribute__((target("avx,f16c,ssse3")))
static inline __m128i rgb_half_codes(__m256 v)
{
    const __m128i h = _mm256_cvtps_ph(v, _MM_FROUND_TO_NEAREST_INT);
    const __m128i negative = _mm_srai_epi16(h, 15);
    const __m128i mag = _mm_and_si128(h, _mm_set1_epi16(32767));
    const __m128i signed_mag = _mm_sub_epi16(_mm_xor_si128(mag, negative), negative);
    return _mm_add_epi16(signed_mag, _mm_set1_epi16(-32768));
}

__attribute__((target("avx,f16c,ssse3")))
static size_t rgb32_to_codes_f16c(const float* src, size_t n, uint16_t* first,
                                  uint16_t* g, uint16_t* third, uint16_t* a)
{
    size_t i = 0;
    for (; n - i >= 8u; i += 8u, src += 24) {
        const __m256 p = _mm256_loadu_ps(src);
        const __m256 q = _mm256_loadu_ps(src + 8);
        const __m256 r = _mm256_loadu_ps(src + 16);
        const __m256 nan = _mm256_or_ps(_mm256_cmp_ps(p, p, _CMP_UNORD_Q),
                          _mm256_or_ps(_mm256_cmp_ps(q, q, _CMP_UNORD_Q),
                                       _mm256_cmp_ps(r, r, _CMP_UNORD_Q)));
        if (_mm256_movemask_ps(nan) != 0) { break; }
        const __m128i x = rgb_half_codes(p);
        const __m128i y = rgb_half_codes(q);
        const __m128i z = rgb_half_codes(r);
        const __m128i v0 = _mm_or_si128(
            _mm_shuffle_epi8(x, _mm_setr_epi8(0, 1, 6, 7, 12, 13, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1)),
            _mm_or_si128(_mm_shuffle_epi8(y, _mm_setr_epi8(-1, -1, -1, -1, -1, -1, 2, 3, 8, 9, 14, 15, -1, -1, -1, -1)),
                         _mm_shuffle_epi8(z, _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 4, 5, 10, 11))));
        _mm_storeu_si128((__m128i*)(void*)(first + i), v0);
        const __m128i v1 = _mm_or_si128(
            _mm_shuffle_epi8(x, _mm_setr_epi8(2, 3, 8, 9, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1)),
            _mm_or_si128(_mm_shuffle_epi8(y, _mm_setr_epi8(-1, -1, -1, -1, -1, -1, 4, 5, 10, 11, -1, -1, -1, -1, -1, -1)),
                         _mm_shuffle_epi8(z, _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 6, 7, 12, 13))));
        _mm_storeu_si128((__m128i*)(void*)(g + i), v1);
        const __m128i v2 = _mm_or_si128(
            _mm_shuffle_epi8(x, _mm_setr_epi8(4, 5, 10, 11, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1)),
            _mm_or_si128(_mm_shuffle_epi8(y, _mm_setr_epi8(-1, -1, -1, -1, 0, 1, 6, 7, 12, 13, -1, -1, -1, -1, -1, -1)),
                         _mm_shuffle_epi8(z, _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 2, 3, 8, 9, 14, 15))));
        _mm_storeu_si128((__m128i*)(void*)(third + i), v2);
        if (a != NULL) {
            _mm_storeu_si128((__m128i*)(void*)(a + i), _mm_set1_epi16(-17408));
        }
    }
    return i;
}
#endif
#endif

int32_t tc_image_packed_to_half_codes(const void* pixels, size_t n,
                                      uint8_t channels, uint8_t sample_bytes,
                                      uint8_t bgr, uint16_t* g, uint16_t* b,
                                      uint16_t* r, uint16_t* a)
{
    if (pixels == NULL || g == NULL || b == NULL || r == NULL ||
        (channels != 3u && channels != 4u) ||
        (sample_bytes != 2u && sample_bytes != 4u) ||
        n > SIZE_MAX / ((size_t)channels * sample_bytes)) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "packed_to_half_codes: invalid layout or buffers");
        return TC_ERR_INVALID_ARGUMENT;
    }
    uint16_t* first = bgr ? b : r;
    uint16_t* third = bgr ? r : b;
    if (sample_bytes == 2u) {
        const uint16_t* src = (const uint16_t*)pixels;
        for (size_t i = 0; i < n; ++i, src += channels) {
            first[i] = tci_half_to_code(src[0]);
            g[i] = tci_half_to_code(src[1]);
            third[i] = tci_half_to_code(src[2]);
            if (a != NULL) { a[i] = channels == 4u ? tci_half_to_code(src[3]) : 0xBC00u; }
        }
    } else {
        size_t i = 0;
#if TCI_F16C
        if (channels == 4u && has_f16c()) {
            i = rgba32_to_codes_f16c((const float*)pixels, n, first, g, third, a);
        }
#ifndef TCI_DISABLE_RGB_F16C
        else if (channels == 3u && has_f16c() && __builtin_cpu_supports("ssse3")) {
            i = rgb32_to_codes_f16c((const float*)pixels, n, first, g, third, a);
        }
#endif
#endif
        const uint8_t* src = (const uint8_t*)pixels + i * channels * 4u;
        for (; i < n; ++i, src += (size_t)channels * 4u) {
            first[i] = tci_half_to_code(tci_f32_to_half(src));
            g[i] = tci_half_to_code(tci_f32_to_half(src + 4));
            third[i] = tci_half_to_code(tci_f32_to_half(src + 8));
            if (a != NULL) { a[i] = channels == 4u ? tci_half_to_code(tci_f32_to_half(src + 12)) : 0xBC00u; }
        }
    }
    return TC_OK;
}


static void half_codes_to_rgba_span(const uint16_t* g, const uint16_t* b,
                                     const uint16_t* r, const uint16_t* a,
                                     size_t n, uint16_t* rgba)
{
    size_t i = 0;
#if defined(TCI_PACK_SSE2)
    for (; n - i >= 8; i += 8, rgba += 32) {
        const __m128i rr = codes_to_half_sse2(_mm_loadu_si128((const __m128i*)(r + i)));
        const __m128i gg = codes_to_half_sse2(_mm_loadu_si128((const __m128i*)(g + i)));
        const __m128i bb = codes_to_half_sse2(_mm_loadu_si128((const __m128i*)(b + i)));
        const __m128i aa = a != NULL
            ? codes_to_half_sse2(_mm_loadu_si128((const __m128i*)(a + i)))
            : _mm_set1_epi16(0x3C00);
        const __m128i rg_lo = _mm_unpacklo_epi16(rr, gg);
        const __m128i rg_hi = _mm_unpackhi_epi16(rr, gg);
        const __m128i ba_lo = _mm_unpacklo_epi16(bb, aa);
        const __m128i ba_hi = _mm_unpackhi_epi16(bb, aa);
        _mm_storeu_si128((__m128i*)(rgba), _mm_unpacklo_epi32(rg_lo, ba_lo));
        _mm_storeu_si128((__m128i*)(rgba + 8), _mm_unpackhi_epi32(rg_lo, ba_lo));
        _mm_storeu_si128((__m128i*)(rgba + 16), _mm_unpacklo_epi32(rg_hi, ba_hi));
        _mm_storeu_si128((__m128i*)(rgba + 24), _mm_unpackhi_epi32(rg_hi, ba_hi));
    }
#elif defined(TCI_PACK_NEON)
    for (; n - i >= 8; i += 8, rgba += 32) {
        uint16x8x4_t packed;
        packed.val[0] = codes_to_half_neon(vld1q_u16(r + i));
        packed.val[1] = codes_to_half_neon(vld1q_u16(g + i));
        packed.val[2] = codes_to_half_neon(vld1q_u16(b + i));
        packed.val[3] = a != NULL
            ? codes_to_half_neon(vld1q_u16(a + i)) : vdupq_n_u16(0x3C00u);
        vst4q_u16(rgba, packed);
    }
#endif
    for (; i < n; ++i, rgba += 4) {
        rgba[0] = tci_code_to_half(r[i]);
        rgba[1] = tci_code_to_half(g[i]);
        rgba[2] = tci_code_to_half(b[i]);
        rgba[3] = a != NULL ? tci_code_to_half(a[i]) : 0x3C00u;
    }
}

int32_t tc_image_half_codes_to_rgba(const uint16_t* g, const uint16_t* b,
                                    const uint16_t* r, const uint16_t* a,
                                    size_t n, uint16_t* rgba)
{
    if (g == NULL || b == NULL || r == NULL || rgba == NULL ||
        n > SIZE_MAX / (4u * sizeof(uint16_t))) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "half_codes_to_rgba: invalid buffers");
        return TC_ERR_INVALID_ARGUMENT;
    }
    half_codes_to_rgba_span(g, b, r, a, n, rgba);
    return TC_OK;
}

int32_t tc_image_half_codes_to_rgba_rows(const uint16_t* g, const uint16_t* b,
                                         const uint16_t* r, const uint16_t* a,
                                         size_t width, size_t height, uint8_t bottom_up,
                                         uint16_t* rgba)
{
    if (g == NULL || b == NULL || r == NULL || rgba == NULL ||
        width == 0 || height == 0 || bottom_up > 1u ||
        width > SIZE_MAX / (4u * sizeof(uint16_t)) / height) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "half_codes_to_rgba_rows: invalid geometry or buffers");
        return TC_ERR_INVALID_ARGUMENT;
    }
    if (bottom_up == 0u) {
        half_codes_to_rgba_span(g, b, r, a, width * height, rgba);
        return TC_OK;
    }
    for (size_t row = height; row > 0; --row) {
        const size_t start = (row - 1u) * width;
        half_codes_to_rgba_span(g + start, b + start, r + start,
                                a != NULL ? a + start : NULL, width, rgba);
        rgba += width * 4u;
    }
    return TC_OK;
}
