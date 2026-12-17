// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/display_list/dl_vertices_geometry.h"

#include <array>
#include <type_traits>

#include "display_list/dl_vertices.h"
#include "impeller/core/device_buffer.h"
#include "impeller/core/formats.h"
#include "impeller/display_list/skia_conversions.h"
#include "impeller/entity/contents/pipelines.h"
#include "impeller/geometry/point.h"
#include "impeller/tessellator/tapered_strokes.h"

namespace impeller {

namespace {

// Fan mode isn't natively supported on Metal backends. Unroll into triangle
// mode by manipulating the index array.
//
// In Triangle fan, the first vertex is shared across all triangles, and then
// each sliding window of two vertices plus that first vertex defines a
// triangle.
static std::vector<uint16_t> fromFanIndices(size_t vertex_count,
                                            size_t index_count,
                                            const uint16_t* indices) {
  std::vector<uint16_t> unrolled_indices;

  // Un-fan index buffer if provided.
  if (index_count > 0u) {
    if (index_count < 3u) {
      return {};
    }

    auto center_point = indices[0];
    for (auto i = 1u; i < index_count - 1; i++) {
      unrolled_indices.push_back(center_point);
      unrolled_indices.push_back(indices[i]);
      unrolled_indices.push_back(indices[i + 1]);
    }
  } else {
    if (vertex_count < 3u) {
      return {};
    }

    // If indices were not provided, create an index buffer that unfans
    // triangles instead of re-writing points, colors, et cetera.
    for (auto i = 1u; i < vertex_count - 1; i++) {
      unrolled_indices.push_back(0);
      unrolled_indices.push_back(i);
      unrolled_indices.push_back(i + 1);
    }
  }
  return unrolled_indices;
}

}  // namespace

// A draw owns its BufferViews independently of the cache, including after
// eviction. Keep only a weak reference to the source so a recycled pointer
// cannot hit a stale mesh. A short history filters out one-shot vertices.
class DlMeshCache {
 public:
  struct Entry {
    std::weak_ptr<const flutter::DlVertices> source;
    Matrix uv;
    VertexBuffer buffers;
    size_t bytes = 0;
    uint64_t last_use = 0;
  };

  static constexpr size_t kBudget = 8 * 1024 * 1024;

  template <typename Build>
  VertexBuffer FindOrBuild(
      const std::shared_ptr<const flutter::DlVertices>& source,
      const Matrix& uv,
      size_t bytes,
      Build build) {
    Entry* oldest = &entries_[0];
    for (auto& entry : entries_) {
      if (entry.bytes && entry.source.expired()) {
        Remove(entry);
      }
      if (entry.bytes && entry.source.lock() == source && entry.uv == uv) {
        entry.last_use = ++clock_;
        return entry.buffers;
      }
      if (entry.last_use < oldest->last_use) {
        oldest = &entry;
      }
    }

    auto& seen = history_[(reinterpret_cast<uintptr_t>(source.get()) >> 5) %
                          history_.size()];
    if (seen.lock() != source) {
      seen = source;
      return {};
    }
    Remove(*oldest);
    while (used_ + bytes > kBudget) {
      Entry* victim = nullptr;
      for (auto& entry : entries_) {
        if (entry.bytes && (!victim || entry.last_use < victim->last_use)) {
          victim = &entry;
        }
      }
      Remove(*victim);
    }
    auto buffers = build();
    if (buffers) {
      *oldest = {source, uv, buffers, bytes, ++clock_};
      used_ += bytes;
    }
    return buffers;
  }

 private:
  void Remove(Entry& entry) {
    used_ -= entry.bytes;
    entry = {};
  }
  std::array<Entry, 32> entries_;
  std::array<std::weak_ptr<const flutter::DlVertices>, 127> history_;
  size_t used_ = 0;
  uint64_t clock_ = 0;
};

DlMeshCache& ContentContext::GetDlMeshCache() const {
  if (!dl_mesh_cache_) {
    dl_mesh_cache_ = std::make_shared<DlMeshCache>();
  }
  return *dl_mesh_cache_;
}

/////// Vertices Geometry ///////

DlVerticesGeometry::DlVerticesGeometry(
    const std::shared_ptr<const flutter::DlVertices>& vertices,
    const ContentContext& renderer,
    bool retain_colors)
    : vertices_(vertices), retain_colors_(retain_colors) {
  performed_normalization_ = MaybePerformIndexNormalization(renderer);
  bounds_ = vertices_->GetBounds();
}

PrimitiveType DlVerticesGeometry::GetPrimitiveType() const {
  switch (vertices_->mode()) {
    case flutter::DlVertexMode::kTriangleFan:
      // Unrolled into triangle mode.
      if (performed_normalization_) {
        return PrimitiveType::kTriangle;
      }
      return PrimitiveType::kTriangleFan;
    case flutter::DlVertexMode::kTriangleStrip:
      return PrimitiveType::kTriangleStrip;
    case flutter::DlVertexMode::kTriangles:
      return PrimitiveType::kTriangle;
  }
}

bool DlVerticesGeometry::HasVertexColors() const {
  return vertices_->strokes() || vertices_->colors() != nullptr;
}

bool DlVerticesGeometry::HasTextureCoordinates() const {
  return vertices_->texture_coordinate_data() != nullptr;
}

std::optional<Rect> DlVerticesGeometry::GetTextureCoordinateCoverage() const {
  if (!HasTextureCoordinates()) {
    return std::nullopt;
  }
  auto vertex_count = vertices_->vertex_count();
  if (vertex_count == 0) {
    return std::nullopt;
  }

  auto first = vertices_->texture_coordinate_data();
  auto left = first->x;
  auto top = first->y;
  auto right = first->x;
  auto bottom = first->y;
  int i = 1;
  for (auto it = first + 1; i < vertex_count; ++it, i++) {
    left = std::min(left, it->x);
    top = std::min(top, it->y);
    right = std::max(right, it->x);
    bottom = std::max(bottom, it->y);
  }
  return Rect::MakeLTRB(left, top, right, bottom);
}

GeometryResult DlVerticesGeometry::GetPositionBuffer(
    const ContentContext& renderer,
    const Entity& entity,
    RenderPass& pass) const {
  int vertex_count = vertices_->vertex_count();
  BufferView vertex_buffer = renderer.GetTransientsDataBuffer().Emplace(
      vertices_->vertex_data(), vertex_count * sizeof(Point), alignof(Point));

  BufferView index_buffer = {};
  auto index_count =
      performed_normalization_ ? indices_.size() : vertices_->index_count();
  const uint16_t* indices_data =
      performed_normalization_ ? indices_.data() : vertices_->indices();
  if (index_count) {
    index_buffer = renderer.GetTransientsIndexesBuffer().Emplace(
        indices_data, index_count * sizeof(uint16_t), alignof(uint16_t));
  }

  return GeometryResult{
      .type = GetPrimitiveType(),
      .vertex_buffer =
          {
              .vertex_buffer = vertex_buffer,
              .index_buffer = index_buffer,
              .vertex_count = index_count > 0 ? index_count : vertex_count,
              .index_type =
                  index_count > 0 ? IndexType::k16bit : IndexType::kNone,
          },
      .transform = entity.GetShaderTransform(pass),
  };
}

GeometryResult DlVerticesGeometry::GetPositionUVColorBuffer(
    Rect texture_coverage,
    Matrix effect_transform,
    const ContentContext& renderer,
    const Entity& entity,
    RenderPass& pass) const {
  using VS = PorterDuffBlendPipeline::VertexShader;

  int vertex_count = vertices_->vertex_count();
  Matrix uv_transform =
      texture_coverage.GetNormalizingTransform() * effect_transform;
  if (const auto* strokes = vertices_->strokes()) {
    const bool color_only = UsesPositionColorLayout();
    const size_t stride =
        color_only ? sizeof(PositionColorVertex) : sizeof(VS::PerVertexData);
    const size_t vertex_bytes = strokes->vertex_count * stride;
    const size_t index_bytes = strokes->index_count * sizeof(uint16_t);
    const size_t bytes = vertex_bytes + index_bytes;
    const auto pack = [&](auto* output, uint8_t* ibo) {
      using Vertex = std::remove_pointer_t<decltype(output)>;
      return WriteTaperedStrokes(
          strokes->input(), vertices_->stroke_length(), strokes->feather,
          strokes->vertex_count, reinterpret_cast<uint16_t*>(ibo),
          strokes->index_count,
          [&](uint32_t v, const float* row, uint32_t, uint32_t ink) {
            const Color core =
                skia_conversions::ToColor(flutter::DlColor(ink)).Premultiply();
            const auto vertex = [&](int i, Color color) {
              const Point p(row[2 * i], row[2 * i + 1]);
              if constexpr (std::is_same_v<Vertex, PositionColorVertex>) {
                return Vertex{.vertices = p, .color = color};
              } else {
                return Vertex{.vertices = p,
                              .texture_coords = uv_transform * p,
                              .color = color};
              }
            };
            output[v] = vertex(0, Color::BlackTransparent());
            output[v + 1] = vertex(1, core);
            output[v + 2] = vertex(2, core);
            output[v + 3] = vertex(3, Color::BlackTransparent());
          });
    };
    const auto write = [&](uint8_t* vbo, uint8_t* ibo) {
      return color_only ? pack(reinterpret_cast<PositionColorVertex*>(vbo), ibo)
                        : pack(reinterpret_cast<VS::PerVertexData*>(vbo), ibo);
    };
    VertexBuffer buffers;
    if (color_only && strokes->vertex_count >= 128 &&
        bytes <= DlMeshCache::kBudget) {
      buffers = renderer.GetDlMeshCache().FindOrBuild(
          vertices_, Matrix(), bytes, [&]() -> VertexBuffer {
            auto allocator = renderer.GetContext()->GetResourceAllocator();
            auto buffer = allocator->CreateBuffer(
                {.storage_mode = StorageMode::kHostVisible, .size = bytes});
            if (!buffer || !buffer->OnGetContents() ||
                !write(buffer->OnGetContents(),
                       buffer->OnGetContents() + vertex_bytes)) {
              return {};
            }
            buffer->Flush();
            return {BufferView(buffer, {0, vertex_bytes}),
                    BufferView(buffer, {vertex_bytes, index_bytes}),
                    strokes->index_count, IndexType::k16bit};
          });
    }
    if (!buffers) {
      // Android uses the same transient arena for vertices and indices.
      // Reserve once: a nested Emplace would reuse the uncommitted offset.
      bool ok = false;
      auto allocation = renderer.GetTransientsDataBuffer().Emplace(
          bytes,
          std::max(alignof(PositionColorVertex), alignof(VS::PerVertexData)),
          [&](uint8_t* data) { ok = write(data, data + vertex_bytes); });
      if (!ok || !allocation) {
        return {};
      }
      buffers = {allocation.Slice(0, vertex_bytes),
                 allocation.Slice(vertex_bytes, index_bytes),
                 strokes->index_count, IndexType::k16bit};
    }
    return {.type = PrimitiveType::kTriangle,
            .vertex_buffer = std::move(buffers),
            .transform = entity.GetShaderTransform(pass)};
  }
  bool has_texture_coordinates = HasTextureCoordinates();
  bool has_colors = HasVertexColors();

  const Point* coordinates = has_texture_coordinates
                                 ? vertices_->texture_coordinate_data()
                                 : vertices_->vertex_data();
  const size_t vertex_bytes = vertex_count * sizeof(VS::PerVertexData);
  auto pack = [&](uint8_t* data) {
    VS::PerVertexData* vtx_contents =
        reinterpret_cast<VS::PerVertexData*>(data);
    const Point* vertex_points = vertices_->vertex_data();
    for (auto i = 0; i < vertex_count; i++) {
      Point texture_coord = coordinates[i];
      Point uv = uv_transform * texture_coord;
      Color color =
          has_colors
              ? skia_conversions::ToColor(vertices_->colors()[i]).Premultiply()
              : Color::BlackTransparent();
      VS::PerVertexData vertex_data = {
          .vertices = vertex_points[i], .texture_coords = uv, .color = color};
      vtx_contents[i] = vertex_data;
    }
  };
  const size_t index_count =
      performed_normalization_ ? indices_.size() : vertices_->index_count();
  const uint16_t* indices_data =
      performed_normalization_ ? indices_.data() : vertices_->indices();
  const size_t index_bytes = index_count * sizeof(uint16_t);
  const size_t bytes = vertex_bytes + index_bytes;
  if (retain_colors_ && has_colors && !has_texture_coordinates &&
      vertices_->mode() == flutter::DlVertexMode::kTriangles &&
      vertex_count >= 128 && bytes <= DlMeshCache::kBudget) {
    auto buffers = renderer.GetDlMeshCache().FindOrBuild(
        vertices_, uv_transform, bytes, [&]() -> VertexBuffer {
          auto allocator = renderer.GetContext()->GetResourceAllocator();
          auto vertex = allocator->CreateBuffer(
              {.storage_mode = StorageMode::kHostVisible,
               .size = vertex_bytes});
          if (!vertex || !vertex->OnGetContents()) {
            return {};
          }
          pack(vertex->OnGetContents());
          vertex->Flush();
          BufferView index;
          if (index_count) {
            auto buffer = allocator->CreateBufferWithCopy(
                reinterpret_cast<const uint8_t*>(indices_data), index_bytes);
            if (!buffer) {
              return {};
            }
            index = DeviceBuffer::AsBufferView(std::move(buffer));
          }
          return {DeviceBuffer::AsBufferView(std::move(vertex)), index,
                  index_count ? index_count : static_cast<size_t>(vertex_count),
                  index_count ? IndexType::k16bit : IndexType::kNone};
        });
    if (buffers) {
      return {.type = GetPrimitiveType(),
              .vertex_buffer = std::move(buffers),
              .transform = entity.GetShaderTransform(pass)};
    }
  }

  BufferView vertex_buffer = renderer.GetTransientsDataBuffer().Emplace(
      vertex_bytes, alignof(VS::PerVertexData), pack);
  BufferView index_buffer = {};
  if (index_count) {
    index_buffer = renderer.GetTransientsIndexesBuffer().Emplace(
        indices_data, index_bytes, alignof(uint16_t));
  }

  return GeometryResult{
      .type = GetPrimitiveType(),
      .vertex_buffer =
          {
              .vertex_buffer = vertex_buffer,
              .index_buffer = index_buffer,
              .vertex_count = index_count > 0 ? index_count : vertex_count,
              .index_type =
                  index_count > 0 ? IndexType::k16bit : IndexType::kNone,
          },
      .transform = entity.GetShaderTransform(pass),
  };
}

std::optional<Rect> DlVerticesGeometry::GetCoverage(
    const Matrix& transform) const {
  return bounds_.TransformBounds(transform);
}

bool DlVerticesGeometry::MaybePerformIndexNormalization(
    const ContentContext& renderer) {
  if (vertices_->mode() == flutter::DlVertexMode::kTriangleFan &&
      !renderer.GetDeviceCapabilities().SupportsTriangleFan()) {
    indices_ = fromFanIndices(vertices_->vertex_count(),
                              vertices_->index_count(), vertices_->indices());
    return true;
  }
  return false;
}

bool DlVerticesGeometry::CanApplyMaskFilter() const {
  return false;
}

}  // namespace impeller
