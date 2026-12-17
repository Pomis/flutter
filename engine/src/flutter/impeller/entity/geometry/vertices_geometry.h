// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_ENTITY_GEOMETRY_VERTICES_GEOMETRY_H_
#define FLUTTER_IMPELLER_ENTITY_GEOMETRY_VERTICES_GEOMETRY_H_

#include "impeller/entity/geometry/geometry.h"
#include "impeller/geometry/vector.h"

namespace impeller {

// Tapered strokes drawn with kDst only consume position and premultiplied RGBA.
struct PositionColorVertex {
  Point vertices;
  Vector4 color;
};
static_assert(sizeof(PositionColorVertex) == 24);

/// @brief A geometry that is created from a vertices object.
class VerticesGeometry : public Geometry {
 public:
  virtual GeometryResult GetPositionUVColorBuffer(
      Rect texture_coverage,
      Matrix effect_transform,
      const ContentContext& renderer,
      const Entity& entity,
      RenderPass& pass) const = 0;

  virtual bool HasVertexColors() const = 0;

  virtual bool HasTextureCoordinates() const = 0;

  virtual std::optional<Rect> GetTextureCoordinateCoverage() const = 0;

  // The buffer writer and the pipeline must agree on the vertex stride.
  virtual bool UsesPositionColorLayout() const { return false; }
};

}  // namespace impeller

#endif  // FLUTTER_IMPELLER_ENTITY_GEOMETRY_VERTICES_GEOMETRY_H_
