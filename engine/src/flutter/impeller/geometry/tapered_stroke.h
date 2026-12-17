// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_GEOMETRY_TAPERED_STROKE_H_
#define FLUTTER_IMPELLER_GEOMETRY_TAPERED_STROKE_H_

#include <cmath>

namespace impeller {

// Keep display-list bounds and rasterized stroke rows on the same tangent,
// including the fallback for a single point or coincident neighbors.
struct TaperedStrokeTangent {
  double x;
  double y;

  static TaperedStrokeTangent Make(double dx, double dy) {
#pragma clang fp contract(off)
    const double length = std::sqrt(dx * dx + dy * dy);
    if (length < 1e-6) {
      return {1, 0};
    }
    return {dx / length, dy / length};
  }
};

}  // namespace impeller
#endif  // FLUTTER_IMPELLER_GEOMETRY_TAPERED_STROKE_H_
