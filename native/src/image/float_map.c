/* Scene-linear FLOAT, TPIM profile 5. Integer knots avoid libm and rounding
 * mode differences. Table indices are IEEE binary16 words, never RGB codes. */
#include <string.h>
#include "topos_codec.h"
#include "topos_image.h"
#include "image/half_map.h"
#include "common/error.h"
#include "common/port_mutex.h"
#include "common/tpool.h"

#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__)) && \
    !defined(_MSC_VER) && !defined(TCI_DISABLE_RGB_F16C)
#include <cpuid.h>
#include <immintrin.h>
#define TCI_FLOAT_F16C 1
#endif

/* Magnitudes: zero, 2^-14, 2^-13, ..., 2^15, 65504. Reserve extra
 * resolution for positive midtones, with a finite shoulder on both sides. */
static const uint16_t knots[2][32] = {
    {161,163,165,167,170,174,181,192,207,228,257,300,360,443,556,700,
     784,837,873,900,921,938,950,961,971,980,988,996,1003,1010,1017,1023},
    {161,159,157,155,153,149,145,139,131,121,109,96,84,73,64,56,
     49,43,38,34,30,26,23,20,17,14,11,8,6,4,2,0}
};

typedef struct {
    uint16_t encode[65536];
    uint16_t decode[4096];
    uint16_t original[4096];
    int ready;
} float_curve;
static float_curve curves[2];
static topos_mutex init_lock = TOPOS_MUTEX_INIT;

static uint32_t knot(unsigned sign, unsigned index, unsigned factor)
{
    if (!sign && index == 31u) { return 1024u * factor - 1u; }
    return knots[sign][index] * factor;
}

/* Round ties towards greater magnitude, consistently in both directions. */
static void init_span(float_curve* lut, unsigned mask, unsigned x, unsigned dx,
                      unsigned y, unsigned next)
{
    const unsigned dy = mask ? y - next : next - y;
    for (unsigned j = 0; j <= dx; ++j) {
        const unsigned step = (j * dy + dx / 2u) / dx;
        lut->encode[mask + x + j] = (uint16_t)(mask ? y - step : y + step);
    }
    for (unsigned j = 0; j <= dy; ++j) {
        const unsigned mag = x + (j * dx + dy / 2u) / dy;
        lut->decode[mask ? y - j : y + j] = (uint16_t)(mag ? mask + mag : 0u);
    }
}

static void init_curve(float_curve* lut, unsigned factor)
{
    for (unsigned sign = 0; sign < 2u; ++sign) {
        const unsigned mask = sign << 15;
        for (unsigned i = 0; i < 31u; ++i) {
            const unsigned x = i * 1024u;
            const unsigned dx = i == 30u ? 1023u : 1024u;
            init_span(lut, mask, x, dx, knot(sign, i, factor), knot(sign, i + 1u, factor));
        }
        for (unsigned i = 0x7c00u; i <= 0x7fffu; ++i) {
            lut->encode[mask + i] = UINT16_MAX;
        }
    }
    /* Unflagged files retain the original inverse. The new shoulder starts
     * at 2.0, with quarter-mantissa segments up to 16, then whole exponents.
     * All interpolation stays in initialization, never in the pixel loop. */
    memcpy(lut->original, lut->decode, sizeof(lut->original));
    static const uint16_t highlights[] = {
        784,801,816,830, 842,856,868,879, 888,897,905,912,
        918,939,956,968,979,987,994,1000,1006,1011,1015,1019
    };
    const unsigned count = (unsigned)(sizeof(highlights) / sizeof(highlights[0]));
    unsigned x = 0x4000u; /* binary16 2.0 */
    for (unsigned i = 0; i + 1u < count; ++i) {
        const unsigned dx = x < 0x4c00u ? 256u : 1024u;
        init_span(lut, 0u, x, dx, highlights[i] * factor, highlights[i + 1u] * factor);
        x += dx;
    }
    init_span(lut, 0u, x, 1023u, highlights[count - 1u] * factor, knot(0u, 31u, factor));
    lut->ready = 1;
}

static const float_curve* curve_for(uint8_t depth)
{
    if (depth != 10u && depth != 12u) { return NULL; }
    float_curve* lut = &curves[depth == 12u];
    topos_mutex_lock(&init_lock);
    if (!lut->ready) { init_curve(lut, depth == 12u ? 4u : 1u); }
    topos_mutex_unlock(&init_lock);
    return lut;
}

static const uint16_t* inverse_table(const float_curve* lut, uint32_t idsc_flags)
{
    return idsc_flags & TC_IMG_IDSC_FLAG_FLOAT_HIGHLIGHTS ? lut->decode : lut->original;
}

const uint16_t* tci_float_inverse_lut(uint8_t depth, uint32_t idsc_flags)
{
    const float_curve* lut = curve_for(depth);
    return lut ? inverse_table(lut, idsc_flags) : NULL;
}

typedef struct {
    const uint16_t* table;
    const void* src;
    uint16_t *first, *green, *third, *alpha;
    size_t start, count;
    unsigned bytes, limit;
    int invalid, use_f16c;
} map_job;

#if defined(TCI_FLOAT_F16C)
static int can_convert(void)
{
    unsigned a, b, c, d;
    return __builtin_cpu_supports("avx") && __get_cpuid(1, &a, &b, &c, &d)
           && (c & bit_F16C) != 0u;
}

__attribute__((target("avx,f16c")))
static void convert_block(const float* src, uint16_t* tmp, size_t n)
{
    for (size_t i = 0; i < n; i += 8u) {
        const __m256 v = _mm256_loadu_ps(src + i);
        _mm_storeu_si128((__m128i*)(void*)(tmp + i),
                         _mm256_cvtps_ph(v, _MM_FROUND_TO_NEAREST_INT));
    }
}
#endif

static void map_span(void* ctx)
{
    map_job* job = (map_job*)ctx;
    const uint16_t* table = job->table;
    const size_t end = job->start + job->count;
    unsigned check = 0;
    if (!job->src) {
        /* One pool dispatch for all three planes. Run the same loop for each
         * plane so adjacent workers never write each other's cache lines. */
        uint16_t* planes[] = {job->first, job->green, job->third};
        for (unsigned p = 0; p < 3u; ++p) {
            uint16_t* plane = planes[p];
            for (size_t i = job->start; i < end; ++i) {
                unsigned v = plane[i];
                check |= v;
                plane[i] = table[v & job->limit];
            }
        }
        job->invalid = check > job->limit;
        return;
    }
    if (!job->green) {
        const uint16_t* src = (const uint16_t*)job->src;
        if (job->limit == UINT16_MAX) {
            for (size_t i = job->start; i < end; ++i) {
                uint16_t v = table[src[i]];
                check |= (unsigned)(v == UINT16_MAX);
                job->first[i] = v;
            }
            job->invalid = check != 0u;
        } else {
            for (size_t i = job->start; i < end; ++i) {
                unsigned v = src[i];
                check |= v;
                job->first[i] = table[v & job->limit];
            }
            job->invalid = check > job->limit;
        }
        return;
    }

    /* Float32 conversion uses bounded per-worker scratch that stays in L1.
     * Combine deinterleaving, companding and validation in the same pass. */
    const size_t channels = job->alpha ? 4u : 3u;
    uint16_t tmp[4 * 256];
    for (size_t off = job->start; off < end;) {
        const size_t n = end - off < 256u ? end - off : 256u;
        const uint16_t* src;
        if (job->bytes == 4u) {
            const float* f = (const float*)job->src + off * channels;
            size_t i = 0;
#if defined(TCI_FLOAT_F16C)
            if (job->use_f16c) {
                i = (channels * n) & ~(size_t)7;
                convert_block(f, tmp, i);
            }
#endif
            for (; i < n * channels; ++i) {
                tmp[i] = tci_f32_to_half((const uint8_t*)(f + i));
            }
            /* Validate before rounding. Compare IEEE bits so even a host
             * with DAZ enabled rejects negative subnormal coverage. */
            if (job->alpha) {
                for (size_t j = 3u; j < 4u * n; j += 4u) {
                    uint32_t v;
                    memcpy(&v, f+j, sizeof(v));
                    check |= (unsigned)(v > 0x3f800000u && v != 0x80000000u) << 16;
                }
            }
            src = tmp;
        } else {
            src = (const uint16_t*)job->src + off * channels;
        }
        if (job->alpha) {
            for (size_t i = 0; i < n; ++i, src += 4) {
                const uint16_t a = table[src[0]], b = table[src[1]], c = table[src[2]];
                job->first[off + i] = a;
                job->green[off + i] = b;
                job->third[off + i] = c;
                job->alpha[off + i] = src[3];
                check |= (unsigned)a | b | c;
                check |= (unsigned)(src[3] > 0x3c00u && src[3] != 0x8000u) << 16;
            }
        } else for (size_t i = 0; i < n; ++i, src += 3) {
            const uint16_t a = table[src[0]], b = table[src[1]], c = table[src[2]];
            job->first[off + i] = a;
            job->green[off + i] = b;
            job->third[off + i] = c;
            check |= (unsigned)a | b | c;
        }
        off += n;
    }
    job->invalid = check > job->limit;
}

static int32_t map_samples(const void* src, size_t n, uint8_t depth, unsigned bytes,
                           uint16_t* first, uint16_t* green, uint16_t* third, uint16_t* alpha,
                           int inverse, uint32_t idsc_flags)
{
    const float_curve* lut = curve_for(depth);
    const unsigned stride = green && !inverse ? (alpha ? 4u : 3u) * bytes : 2u;
    if (!lut || (!src && !(inverse && green && third)) || !first || n > SIZE_MAX / stride) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "FLOAT: invalid buffers or depth");
        return TC_ERR_INVALID_ARGUMENT;
    }
    const uint16_t* table = inverse ? inverse_table(lut, idsc_flags) : lut->encode;
    uint32_t workers = n >= 262144u ? (uint32_t)tc_dev_thread_count() : 1u;
    if (workers < 1u || workers > TC_SLICE_MAX_THREADS) { workers = 1u; }
    map_job spans[TC_SLICE_MAX_THREADS];
    tc_job jobs[TC_SLICE_MAX_THREADS];
    int fast = 0;
#if defined(TCI_FLOAT_F16C)
    if (bytes == 4u) { fast = can_convert(); }
#endif
    size_t off = 0;
    for (uint32_t i = 0; i < workers; ++i) {
        const size_t count = (n - off) / (workers - i);
        spans[i] = (map_job){table, src, first, green, third, alpha,
                             off, count, bytes, inverse || green ? (1u << depth) - 1u : UINT16_MAX,
                             0, fast};
        jobs[i] = (tc_job){map_span, &spans[i]};
        off += count;
    }
    if (workers == 1u) { map_span(spans); }
    else { (void)tc_parallel_for(jobs, workers, workers); }
    for (uint32_t i = 0; i < workers; ++i) {
        if (spans[i].invalid) {
            tc_set_error(TC_ERR_INVALID_ARGUMENT, "FLOAT: non-finite sample or out-of-range code");
            return TC_ERR_INVALID_ARGUMENT;
        }
    }
    return TC_OK;
}

int32_t tc_image_float_codes_to_half(const uint16_t* src, size_t n, uint8_t depth, uint16_t* dst)
{
    return map_samples(src, n, depth, 2u, dst, NULL, NULL, NULL, 1, TC_IMG_IDSC_FLAG_FLOAT_HIGHLIGHTS);
}

int32_t tc_image_half_to_float_codes(const uint16_t* src, size_t n, uint8_t depth, uint16_t* dst)
{
    return map_samples(src, n, depth, 2u, dst, NULL, NULL, NULL, 0, 0u);
}

int32_t tc_image_packed_to_float_codes(const void* src, size_t n, uint8_t bytes, uint8_t bgr,
                                       uint8_t depth, uint16_t* g, uint16_t* b, uint16_t* r)
{
    if (!g || !b || !r || bgr > 1u || (bytes != 2u && bytes != 4u)) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "FLOAT: invalid packed input");
        return TC_ERR_INVALID_ARGUMENT;
    }
    return map_samples(src, n, depth, bytes, bgr ? b : r, g, bgr ? r : b, NULL, 0, 0u);
}

int32_t tc_image_rgba_to_float_codes(const void* src, size_t n, uint8_t bytes, uint8_t bgr,
                                     uint8_t depth, uint16_t* g, uint16_t* b, uint16_t* r,
                                     uint16_t* a)
{
    if (!g || !b || !r || !a || bgr > 1u || (bytes != 2u && bytes != 4u)) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "FLOAT: invalid RGBA input");
        return TC_ERR_INVALID_ARGUMENT;
    }
    return map_samples(src, n, depth, bytes, bgr ? b : r, g, bgr ? r : b, a, 0, 0u);
}

int32_t tc_image_float_planes_to_half(uint16_t* g, uint16_t* b, uint16_t* r, size_t n,
                                     uint8_t depth)
{
    return tc_image_float_planes_to_half_ex(g, b, r, n, depth, TC_IMG_IDSC_FLAG_FLOAT_HIGHLIGHTS);
}

int32_t tc_image_float_planes_to_half_ex(uint16_t* g, uint16_t* b, uint16_t* r, size_t n,
                                        uint8_t depth, uint32_t idsc_flags)
{
    if (idsc_flags & ~(TC_IMG_IDSC_FLAG_ORIENTATION_NORMALIZED | TC_IMG_IDSC_FLAG_FLOAT_HIGHLIGHTS)) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "FLOAT: unknown IDSC flags");
        return TC_ERR_INVALID_ARGUMENT;
    }
    return map_samples(NULL, n, depth, 2u, g, b, r, NULL, 1, idsc_flags);
}

/* Legacy full-range SDR delivery. Build the two quantizers once, then do
 * clamp, round-even and GBR -> packed BGR in a single streaming pass.
 * The opaque CPU path multiplies in binary64. Round the exact dyadic
 * product once, including values just above a 16-bit half-way point. */
static uint16_t sdr_table[2][65536];
static int sdr_ready;

static void init_sdr_table(void)
{
    for (unsigned d = 0; d < 2u; ++d) {
        const unsigned scale = d ? 65535u : 255u;
        /* Negative words are zero by static initialization. */
        for (unsigned h = 0; h < 0x3c00u; ++h) {
            const unsigned exp = h >> 10;
            const unsigned mant = exp ? (1024u + (h & 1023u)) : h;
            const unsigned shift = exp ? (25u - exp) : 24u;
            const unsigned product = mant * scale;
            const unsigned bias = (1u << (shift - 1u)) - 1u + ((product >> shift) & 1u);
            sdr_table[d][h] = (uint16_t)((product + bias) >> shift);
        }
        for (unsigned h = 0x3c00u; h < 0x7c00u; ++h) { sdr_table[d][h] = (uint16_t)scale; }
    }
    sdr_ready = 1;
}

typedef struct {
    const uint16_t *g, *b, *r, *table;
    size_t count;
    void* dst;
    unsigned wide, peak, invalid;
} sdr_job;

static void sdr_span(void* arg)
{
    sdr_job* job = (sdr_job*)arg;
    const uint16_t* lut = job->table;
    unsigned peak = 0, invalid = 0;
    for (size_t i = 0; i < job->count; ++i) {
        const unsigned b = job->b[i], g = job->g[i], r = job->r[i];
        invalid |= ((b & 0x7fffu) >= 0x7c00u) | ((g & 0x7fffu) >= 0x7c00u) | ((r & 0x7fffu) >= 0x7c00u);
        if (b < 0x8000u && b > peak) { peak = b; }
        if (g < 0x8000u && g > peak) { peak = g; }
        if (r < 0x8000u && r > peak) { peak = r; }
        if (job->wide) {
            uint16_t* p = (uint16_t*)job->dst + 3u * i;
            p[0] = lut[b]; p[1] = lut[g]; p[2] = lut[r];
        } else {
            uint8_t* p = (uint8_t*)job->dst + 3u * i;
            p[0] = (uint8_t)lut[b]; p[1] = (uint8_t)lut[g]; p[2] = (uint8_t)lut[r];
        }
    }
    job->peak = peak;
    job->invalid = invalid;
}

int32_t tc_image_half_to_sdr_bgr(const uint16_t* g, const uint16_t* b, const uint16_t* r,
                                 size_t n, uint8_t depth, void* dst, uint16_t* peak_half)
{
    if (!g || !b || !r || !dst || !peak_half || (depth != 8u && depth != 16u)
            || n > SIZE_MAX / (depth == 16u ? 6u : 3u)) {
        tc_set_error(TC_ERR_INVALID_ARGUMENT, "FLOAT: invalid SDR buffers or depth");
        return TC_ERR_INVALID_ARGUMENT;
    }
    topos_mutex_lock(&init_lock);
    if (!sdr_ready) { init_sdr_table(); }
    topos_mutex_unlock(&init_lock);
    const unsigned wide = depth == 16u;
    uint32_t workers = n >= 262144u ? (uint32_t)tc_dev_thread_count() : 1u;
    if (workers < 1u || workers > TC_SLICE_MAX_THREADS) { workers = 1u; }
    sdr_job spans[TC_SLICE_MAX_THREADS];
    tc_job jobs[TC_SLICE_MAX_THREADS];
    size_t off = 0;
    for (uint32_t i = 0; i < workers; ++i) {
        const size_t count = (n - off) / (workers - i);
        spans[i] = (sdr_job){g + off, b + off, r + off, sdr_table[wide], count,
                             (uint8_t*)dst + off * (wide ? 6u : 3u), wide, 0u, 0u};
        jobs[i] = (tc_job){sdr_span, &spans[i]};
        off += count;
    }
    if (workers == 1u) { sdr_span(spans); }
    else { (void)tc_parallel_for(jobs, workers, workers); }
    unsigned peak = 0;
    for (uint32_t i = 0; i < workers; ++i) {
        if (spans[i].invalid) {
            tc_set_error(TC_ERR_INVALID_ARGUMENT, "FLOAT: non-finite SDR input");
            return TC_ERR_INVALID_ARGUMENT;
        }
        if (spans[i].peak > peak) { peak = spans[i].peak; }
    }
    *peak_half = (uint16_t)peak;
    return TC_OK;
}
