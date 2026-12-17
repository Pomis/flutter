// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_TESSELLATOR_TAPERED_STROKES_H_
#define FLUTTER_IMPELLER_TESSELLATOR_TAPERED_STROKES_H_

#include <cmath>
#include <cstdint>

#include "impeller/geometry/tapered_stroke.h"

namespace impeller {

// Synchronous leaf ABI. Each stroke is a point count followed by that many
// (x, y, half-width, ARGB32) tuples. Sizes are exact element counts, not bytes.
// positions has 2 * vertex_count floats, colors has vertex_count words.
// Discard all outputs on failure. No pointer is retained.
extern "C"
#if defined(_WIN32)
    __declspec(dllexport)
#else
    __attribute__((visibility("default")))
#endif
    bool InternalFlutter_TaperedStrokesV1(const double* input,
                                          uint32_t length,
                                          double feather,
                                          float* positions,
                                          uint32_t* colors,
                                          uint32_t vertex_count,
                                          uint16_t* indices,
                                          uint32_t index_count);

// Build one shaded material cut in the ordinary tapered-stroke format.
// Input: weight, dim/bright/highlight RGB triples, then one tuple per point
// (x, y, light, sheen, thinning, floor, alpha). Only [first,last] has
// lighting. Return the kept point count, 0 for invisible, -1 for invalid.
// Lengths are in doubles. The two buffers must be distinct.
extern "C"
#if defined(_WIN32)
    __declspec(dllexport)
#else
    __attribute__((visibility("default")))
#endif
    int32_t InternalFlutter_ShadedHatchV1(const double* input,
                                          uint32_t length,
                                          uint32_t first,
                                          uint32_t last,
                                          bool straight,
                                          double* output,
                                          uint32_t capacity);

// Shared by the CPU reference and Impeller's mapped buffer writer.
// Each callback consumes four float positions and the two ARGB colors.
template <class Emit>
bool WriteTaperedStrokes(const double* input,
                         uint32_t length,
                         double feather,
                         uint32_t vertex_count,
                         uint16_t* indices,
                         uint32_t index_count,
                         Emit emit) {
#pragma clang fp contract(off)
  if (!input || !indices || !(feather > 0) || !std::isfinite(feather) ||
      vertex_count > 65536 || !vertex_count || length > vertex_count ||
      index_count > vertex_count / 4 * 18) {
    return false;
  }

  uint32_t offset = 0, v = 0, next_index = 0;
  while (offset < length) {
    const double count = input[offset++];
    if (!(count >= 1 && count <= (length - offset) / 4)) {
      return false;
    }
    const auto n = static_cast<uint32_t>(count);
    if (count != n || (n + 2) * 4 > vertex_count - v ||
        (n + 1) * 18 > index_count - next_index) {
      return false;
    }
    const auto first = v;
    v += 4;  // Transparent start cap.
    double tx = 0, ty = 0;
    for (uint32_t i = 0; i < n; i++, v += 4, offset += 4) {
      const auto* p = input + offset;
      const auto* prev = i == 0 ? p : p - 4;
      const auto* next = i + 1 == n ? p : p + 4;
      const double half = std::abs(p[2]);
      if (!std::isfinite(p[0]) || !std::isfinite(p[1]) ||
          !std::isfinite(half) || !(p[3] >= 0 && p[3] <= UINT32_MAX)) {
        return false;
      }
      const auto tangent =
          TaperedStrokeTangent::Make(next[0] - prev[0], next[1] - prev[1]);
      tx = tangent.x;
      ty = tangent.y;
      auto ink = static_cast<uint32_t>(p[3]);
      const auto rgb = ink & 0x00ffffff;
      double core = half - feather;
      if (half < feather) {
        core = 0;
        const double w = half / feather;
        const double coverage = 2 * w / (w + 1);
        const double alpha = (ink >> 24) / 255.0;
        ink = (static_cast<uint32_t>(alpha * coverage * 255 + 0.5) << 24) | rgb;
      }
      const double outer = half + feather;
      float row[8];
      row[0] = p[0] - ty * outer;
      row[1] = p[1] + tx * outer;
      row[2] = p[0] - ty * core;
      row[3] = p[1] + tx * core;
      row[4] = p[0] + ty * core;
      row[5] = p[1] - tx * core;
      row[6] = p[0] + ty * outer;
      row[7] = p[1] - tx * outer;
      emit(v, row, rgb, ink);
      // The caps extend the first and last *rounded* row by half a pixel.
      if (i == 0 || i + 1 == n) {
        float cap[8];
        const double dx = tx * feather;
        const double dy = ty * feather;
        if (i == 0) {
          for (int k = 0; k < 8; k += 2) {
            cap[k] = row[k] - dx;
            cap[k + 1] = row[k + 1] - dy;
          }
          emit(first, cap, rgb, rgb);
        }
        if (i + 1 == n) {
          for (int k = 0; k < 8; k += 2) {
            cap[k] = row[k] + dx;
            cap[k + 1] = row[k + 1] + dy;
          }
          emit(v + 4, cap, rgb, rgb);
        }
      }
    }
    // Three quads per span. Never join the caps of adjacent strokes.
    for (auto r = first; r < v; r += 4) {
      for (auto a = r; a < r + 3; a++) {
        indices[next_index++] = a;
        indices[next_index++] = a + 1;
        indices[next_index++] = a + 4;
        indices[next_index++] = a + 1;
        indices[next_index++] = a + 5;
        indices[next_index++] = a + 4;
      }
    }
    v += 4;
  }
  return v == vertex_count && next_index == index_count;
}

}  // namespace impeller
#endif  // FLUTTER_IMPELLER_TESSELLATOR_TAPERED_STROKES_H_
