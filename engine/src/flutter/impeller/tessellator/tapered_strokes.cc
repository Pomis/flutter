// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/tessellator/tapered_strokes.h"

#include <algorithm>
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

int32_t InternalFlutter_ShadedHatchV1(const double* input,
                                      uint32_t length,
                                      uint32_t first,
                                      uint32_t last,
                                      bool straight,
                                      double* output,
                                      uint32_t capacity) {
#pragma clang fp contract(off)
  constexpr uint32_t header = 10;
  constexpr uint32_t stride = 7;
  if (!input || !output || length < header + 2 * stride ||
      (length - header) % stride != 0) {
    return -1;
  }
  const uint32_t n = (length - header) / stride;
  if (n > 241 || first > last || last >= n || capacity < 1 + 4 * n) {
    return -1;
  }
  for (uint32_t j = 0; j < header; ++j) {
    if (!std::isfinite(input[j])) {
      return -1;
    }
  }
  bool visible = false;
  uint32_t kept = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const auto* p = input + header + stride * i;
    const auto* sample = input + header + stride * std::clamp(i, first, last);
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) ||
        !std::isfinite(sample[2]) || !std::isfinite(sample[3]) ||
        !(sample[6] >= 0 && sample[6] <= 255) ||
        sample[6] != static_cast<uint32_t>(sample[6])) {
      return -1;
    }
    const double tone = std::clamp(sample[2] + sample[3], 0.0, 1.0);
    const double width =
        i < first || i > last
            ? 0
            : input[0] * 0.5 * (p[5] + (1 - p[5]) * tone) * p[4];
    if (!std::isfinite(width)) {
      return -1;
    }
    visible |= width != 0;

    // Match _toneInkAlpha in double precision, including both highlights.
    const double lit = std::clamp(sample[2], 0.0, 1.0);
    const double glow = std::clamp(sample[3], 0.0, 1.0);
    const double t = std::min(1.0, lit / 0.8);
    const double u = (lit - 0.8) / 0.2 * 0.55;
    uint32_t ink = static_cast<uint32_t>(sample[6]);
    for (int j = 1; j <= 3; ++j) {
      const auto mix = [](double a, double b, double f) {
        return std::clamp(a * (1 - f) + b * f, 0.0, 1.0);
      };
      double value = mix(input[j], input[j + 3], t);
      if (lit > 0.8) {
        value = mix(value, input[j + 6], u);
      }
      if (glow != 0) {
        value = mix(value, input[j + 6], glow);
      }
      ink = (ink << 8) | static_cast<uint32_t>(std::round(value * 255));
    }

    // Replace the middle of a constant run, preserving both endpoints.
    double* row = output + 1 + 4 * kept;
    if (straight && n > 3 && kept >= 2 && row[-2] == width &&
        row[-6] == width && row[-1] == ink && row[-5] == ink) {
      row -= 4;
    } else {
      ++kept;
    }
    row[0] = p[0];
    row[1] = p[1];
    row[2] = width;
    row[3] = ink;
  }
  output[0] = visible ? kept : 0;
  return static_cast<int32_t>(output[0]);
}

}  // namespace impeller
