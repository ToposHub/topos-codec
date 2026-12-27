/* Lossless V7-R2 coverage bands (alpha slice k3=1). See image spec §16. */
#ifndef TC_COMPACT_ALPHA_H
#define TC_COMPACT_ALPHA_H
#include "../bitstream/bitio.h"
#include "../bitstream/frame_header.h"
#include "../bitstream/slice_map.h"

/* scratch is the existing alpha residual area (4 bytes per coded pixel). */
int32_t tc_compact_alpha_encode(tc_bitwriter* bw, const uint16_t* src, uint32_t width,
                                uint32_t rows, uint8_t* scratch);
int32_t tc_compact_alpha_decode(const uint8_t* src, const topos_slice_header* slice,
                                const topos_frame_header* fh, uint16_t* prev, uint16_t* cur,
                                uint16_t* dst, size_t stride, uint32_t dst_w, uint32_t dst_h);
#endif
