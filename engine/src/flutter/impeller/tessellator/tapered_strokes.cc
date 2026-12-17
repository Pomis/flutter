// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/tessellator/tapered_strokes.h"

#include <cstring>

namespace impeller {

bool InternalFlutter_TaperedStrokesV1(const double* input,
                                      uint32_t length,
                                      double feather,
                                      float* positions,
                                      uint32_t* colors,
                                      uint32_t vertex_count,
                                      uint16_t* indices,
                                      uint32_t index_count) {
  if (!positions || !colors) {
    return false;
  }
  return WriteTaperedStrokes(
      input, length, feather, vertex_count, indices, index_count,
      [&](uint32_t v, const float* row, uint32_t rgb, uint32_t ink) {
        memcpy(positions + v * 2, row, 8 * sizeof(float));
        colors[v] = colors[v + 3] = rgb;
        colors[v + 1] = colors[v + 2] = ink;
      });
}

}  // namespace impeller
