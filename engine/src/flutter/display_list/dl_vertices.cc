// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/display_list/dl_vertices.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "flutter/display_list/utils/dl_accumulation_rect.h"
#include "flutter/fml/logging.h"
#include "impeller/geometry/tapered_stroke.h"

namespace flutter {

using Flags = DlVertices::Builder::Flags;

static void DlVerticesDeleter(void* p) {
  // Some of our target environments would prefer a sized delete,
  // but other target environments do not have that operator.
  // Use an unsized delete until we get better agreement in the
  // environments.
  // See https://github.com/flutter/flutter/issues/100327
  ::operator delete(p);
}

static size_t bytes_needed(int vertex_count, Flags flags, int index_count) {
  int needed = sizeof(DlVertices);
  // We always have vertices
  needed += vertex_count * sizeof(DlPoint);
  if (flags.has_texture_coordinates) {
    needed += vertex_count * sizeof(DlPoint);
  }
  if (flags.has_colors) {
    needed += vertex_count * sizeof(DlColor);
  }
  if (index_count > 0) {
    needed += index_count * sizeof(uint16_t);
  }
  return needed;
}

std::shared_ptr<DlVertices> DlVertices::Make(
    DlVertexMode mode,
    int vertex_count,
    const DlPoint vertices[],
    const DlPoint texture_coordinates[],
    const DlColor colors[],
    int index_count,
    const uint16_t indices[],
    const DlRect* bounds) {
  if (!vertices || vertex_count <= 0) {
    vertex_count = 0;
    texture_coordinates = nullptr;
    colors = nullptr;
  }
  if (!indices || index_count <= 0) {
    index_count = 0;
    indices = nullptr;
  }

  Flags flags;
  FML_DCHECK(!flags.has_texture_coordinates);
  FML_DCHECK(!flags.has_colors);
  if (texture_coordinates) {
    flags |= Builder::kHasTextureCoordinates;
  }
  if (colors) {
    flags |= Builder::kHasColors;
  }
  Builder builder(mode, vertex_count, flags, index_count);

  builder.store_vertices(vertices);
  if (texture_coordinates) {
    builder.store_texture_coordinates(texture_coordinates);
  }
  if (colors) {
    builder.store_colors(colors);
  }
  if (indices) {
    builder.store_indices(indices);
  }
  if (bounds != nullptr) {
    builder.store_bounds(*bounds);
  }

  return builder.build();
}

namespace {

// A V3 line replaces 17 (x, y, half width, color) samples with the
// parameters of a straight hatch and its built-in radial weight profile.
constexpr uint32_t kHatchWords = 16;
constexpr uint32_t kHatchSamples = 17;
constexpr uint32_t kSampleWords = 1 + 4 * kHatchSamples;

bool ExpandTaperedInput(const double* src,
                        uint32_t words,
                        double* dst,
                        uint32_t hatches) {
#pragma clang fp contract(off)
  // Ordinary strokes use the original V2 representation. Never trust a
  // command to advance beyond either the source or the reserved output.
  while (words) {
    const double tag = src[0];
    if (tag != -17) {
      if (!(tag >= 1 && tag <= (words - 1) / 4) ||
          tag != static_cast<uint32_t>(tag)) {
        return false;
      }
      const uint32_t count = 1 + static_cast<uint32_t>(tag) * 4;
      memcpy(dst, src, count * sizeof(double));
      src += count;
      dst += count;
      words -= count;
      continue;
    }
    if (!hatches || words < kHatchWords) {
      return false;
    }
    const double mx = src[1], my = src[2];
    const double dx = src[3], dy = src[4];
    const double wx = src[5], wy = src[6];
    const double reach = src[7], width = src[8], ink = src[9];
    const double w = src[10], h = src[11];
    const double cx = src[12] * w, cy = src[13] * h;
    const double inner = src[14], edge = src[15];
    if (!(inner >= 0 && inner < 1.2 && edge > 0 && edge <= 1 &&
          std::isfinite(w) && std::isfinite(h) && std::isfinite(cx) &&
          std::isfinite(cy) && width != 0)) {
      return false;
    }
    *dst++ = kHatchSamples;
    for (uint32_t k = 0; k < kHatchSamples; ++k) {
      const double along = reach * (2.0 * k / (kHatchSamples - 1) - 1);
      const double x = mx + dx * along + wx;
      const double y = my + dy * along + wy;
      const double u = (x - cx) / std::max(1e-6, x < cx ? cx : w - cx);
      const double v = (y - cy) / std::max(1e-6, y < cy ? cy : h - cy);
      const double radius = std::sqrt(u * u + v * v);
      const double t = std::clamp((radius - inner) / (1.2 - inner), 0.0, 1.0);
      const double weight = edge + (1 - edge) * (1 - t * t * (3 - 2 * t));
      *dst++ = x;
      *dst++ = y;
      *dst++ = width * 0.5 * std::clamp(weight, 0.0, 1.0);
      *dst++ = ink;
    }
    --hatches;
    src += kHatchWords;
    words -= kHatchWords;
  }
  return hatches == 0;
}

}  // namespace

std::shared_ptr<DlVertices> DlVertices::MakeTapered(const double* input,
                                                    uint32_t length,
                                                    double feather,
                                                    uint32_t hatch_count) {
#pragma clang fp contract(off)
  constexpr uint32_t max_vertices = 1u << 16;
  if (!input || length == 0 || length > max_vertices ||
      !std::isfinite(feather) || feather <= 0) {
    return nullptr;
  }
  constexpr uint32_t extra_words = kSampleWords - kHatchWords;
  if (hatch_count > length / kHatchWords ||
      hatch_count > (max_vertices - length) / extra_words) {
    return nullptr;
  }
  const uint32_t source_length = length;
  length += hatch_count * extra_words;
  // Expand directly into immutable storage. The raster thread always sees
  // the same rows, regardless of which commands were submitted.
  auto* storage = ::operator new(sizeof(DlVertices) + sizeof(TaperedStrokes) +
                                 length * sizeof(double));
  auto result = std::shared_ptr<DlVertices>(
      new (storage) DlVertices(DlVertexMode::kTriangles, 0, Builder::kNone, 0),
      DlVerticesDeleter);
  auto* batch = new (result.get() + 1) TaperedStrokes{feather, 0, 0};
  if (!hatch_count) {
    memcpy(batch + 1, input, length * sizeof(double));
  } else if (!ExpandTaperedInput(input, source_length,
                                 reinterpret_cast<double*>(batch + 1),
                                 hatch_count)) {
    return nullptr;
  }
  const auto* data = batch->input();
  float left = std::numeric_limits<float>::infinity();
  float top = left;
  float right = -left;
  float bottom = -top;
  uint32_t offset = 0;
  while (offset < length) {
    const double count = data[offset++];
    if (!(count >= 1 && count <= (length - offset) / 4)) {
      return nullptr;
    }
    const auto n = static_cast<uint32_t>(count);
    if (count != n || (n + 2) * 4 > max_vertices - batch->vertex_count) {
      return nullptr;
    }
    batch->vertex_count += (n + 2) * 4;
    batch->index_count += (n + 1) * 18;
    for (uint32_t i = 0; i < n; ++i, offset += 4) {
      const auto* p = data + offset;
      const double outer = std::abs(p[2]) + feather;
      constexpr double limit = std::numeric_limits<float>::max() / 2;
      if (!(std::abs(p[0]) + outer + feather <= limit &&
            std::abs(p[1]) + outer + feather <= limit && p[3] >= 0 &&
            p[3] <= UINT32_MAX)) {
        return nullptr;
      }
      // A loose display-list bound can change layer origins and filtering.
      // Skip interior rows only when even the widest possible fringe and
      // rounded cap cannot enlarge the exact bounds already accumulated.
      const double cap = (i == 0 || i + 1 == n) ? feather : 0;
      if (static_cast<float>(p[0] - outer) - cap >= left &&
          static_cast<float>(p[0] + outer) + cap <= right &&
          static_cast<float>(p[1] - outer) - cap >= top &&
          static_cast<float>(p[1] + outer) + cap <= bottom) {
        continue;
      }
      const auto* prev = i == 0 ? p : p - 4;
      const auto* next = i + 1 == n ? p : p + 4;
      const auto t = impeller::TaperedStrokeTangent::Make(next[0] - prev[0],
                                                          next[1] - prev[1]);
      // The two core vertices are between the outer vertices. Caps are
      // translated from the rounded float row, just like the mesh writer.
      const double dx = std::abs(t.y) * outer;
      const double dy = std::abs(t.x) * outer;
      const float x0 = p[0] - dx, x1 = p[0] + dx;
      const float y0 = p[1] - dy, y1 = p[1] + dy;
      const auto include = [&](double x, double y) {
        left = std::min(left, static_cast<float>(x0 + x));
        right = std::max(right, static_cast<float>(x1 + x));
        top = std::min(top, static_cast<float>(y0 + y));
        bottom = std::max(bottom, static_cast<float>(y1 + y));
      };
      include(0, 0);
      if (i == 0) {
        include(-t.x * feather, -t.y * feather);
      }
      if (i + 1 == n) {
        include(t.x * feather, t.y * feather);
      }
    }
  }
  result->stroke_length_ = length;
  result->bounds_ = DlRect::MakeLTRB(left, top, right, bottom);
  return result;
}

size_t DlVertices::size() const {
  if (stroke_length_) {
    return sizeof(DlVertices) + sizeof(TaperedStrokes) +
           stroke_length_ * sizeof(double);
  }
  return bytes_needed(vertex_count_,
                      {{texture_coordinates_offset_ > 0, colors_offset_ > 0}},
                      index_count_);
}

static DlRect compute_bounds(const DlPoint* points, int count) {
  AccumulationRect accumulator;
  for (int i = 0; i < count; i++) {
    accumulator.accumulate(points[i]);
  }
  return accumulator.GetBounds();
}

DlVertices::DlVertices(DlVertexMode mode,
                       int unchecked_vertex_count,
                       const DlPoint* vertices,
                       const DlPoint* texture_coordinates,
                       const DlColor* colors,
                       int unchecked_index_count,
                       const uint16_t* indices,
                       const DlRect* bounds)
    : mode_(mode),
      vertex_count_(std::max(unchecked_vertex_count, 0)),
      index_count_(indices ? std::max(unchecked_index_count, 0) : 0) {
  bounds_ = bounds ? *bounds : compute_bounds(vertices, vertex_count_);

  char* pod = reinterpret_cast<char*>(this);
  size_t offset = sizeof(DlVertices);

  auto advance = [pod, &offset](auto* src, int count) {
    if (src != nullptr && count > 0) {
      size_t bytes = count * sizeof(*src);
      memcpy(pod + offset, src, bytes);
      size_t ret = offset;
      offset += bytes;
      return ret;
    } else {
      return static_cast<size_t>(0);
    }
  };

  vertices_offset_ = advance(vertices, vertex_count_);
  texture_coordinates_offset_ = advance(texture_coordinates, vertex_count_);
  colors_offset_ = advance(colors, vertex_count_);
  indices_offset_ = advance(indices, index_count_);
  FML_DCHECK(offset == bytes_needed(vertex_count_,
                                    {{!!texture_coordinates, !!colors}},
                                    index_count_));
}

DlVertices::DlVertices(const DlVertices* other)
    : DlVertices(other->mode_,
                 other->vertex_count_,
                 other->vertex_data(),
                 other->texture_coordinate_data(),
                 other->colors(),
                 other->index_count_,
                 other->indices(),
                 &other->bounds_) {
  if (other->stroke_length_) {
    stroke_length_ = other->stroke_length_;
    memcpy(this + 1, other->strokes(), size() - sizeof(DlVertices));
  }
}

DlVertices::DlVertices(DlVertexMode mode,
                       int unchecked_vertex_count,
                       Flags flags,
                       int unchecked_index_count)
    : mode_(mode),
      vertex_count_(std::max(unchecked_vertex_count, 0)),
      index_count_(std::max(unchecked_index_count, 0)) {
  char* pod = reinterpret_cast<char*>(this);
  size_t offset = sizeof(DlVertices);

  auto advance = [pod, &offset](size_t size, int count) {
    if (count > 0) {
      size_t bytes = count * size;
      memset(pod + offset, 0, bytes);
      size_t ret = offset;
      offset += bytes;
      return ret;
    } else {
      return static_cast<size_t>(0);
    }
  };

  vertices_offset_ = advance(sizeof(DlPoint), vertex_count_);
  texture_coordinates_offset_ = advance(
      sizeof(DlPoint), flags.has_texture_coordinates ? vertex_count_ : 0);
  colors_offset_ =
      advance(sizeof(DlColor), flags.has_colors ? vertex_count_ : 0);
  indices_offset_ = advance(sizeof(uint16_t), index_count_);
  FML_DCHECK(offset == bytes_needed(vertex_count_, flags, index_count_));
  FML_DCHECK((vertex_count_ != 0) == (vertex_data() != nullptr));
  FML_DCHECK((vertex_count_ != 0 && flags.has_texture_coordinates) ==
             (texture_coordinate_data() != nullptr));
  FML_DCHECK((vertex_count_ != 0 && flags.has_colors) == (colors() != nullptr));
  FML_DCHECK((index_count_ != 0) == (indices() != nullptr));
}

bool DlVertices::operator==(DlVertices const& other) const {
  if (stroke_length_ || other.stroke_length_) {
    return stroke_length_ == other.stroke_length_ &&
           memcmp(strokes(), other.strokes(), size() - sizeof(DlVertices)) == 0;
  }
  auto lists_equal = [](auto* a, auto* b, int count) {
    if (a == nullptr || b == nullptr) {
      return a == b;
    }
    for (int i = 0; i < count; i++) {
      if (a[i] != b[i]) {
        return false;
      }
    }
    return true;
  };
  return                                                                 //
      mode_ == other.mode_ &&                                            //
      vertex_count_ == other.vertex_count_ &&                            //
      lists_equal(vertex_data(), other.vertex_data(), vertex_count_) &&  //
      lists_equal(texture_coordinate_data(),                             //
                  other.texture_coordinate_data(),                       //
                  vertex_count_) &&                                      //
      lists_equal(colors(), other.colors(), vertex_count_) &&            //
      index_count_ == other.index_count_ &&                              //
      lists_equal(indices(), other.indices(), index_count_);
}

DlVertices::Builder::Builder(DlVertexMode mode,
                             int vertex_count,
                             Flags flags,
                             int index_count)
    : needs_texture_coords_(flags.has_texture_coordinates),
      needs_colors_(flags.has_colors),
      needs_indices_(index_count > 0) {
  vertex_count = std::max(vertex_count, 0);
  index_count = std::max(index_count, 0);
  void* storage =
      ::operator new(bytes_needed(vertex_count, flags, index_count));
  vertices_.reset(new (storage)
                      DlVertices(mode, vertex_count, flags, index_count),
                  DlVerticesDeleter);
}

static void store_points(char* dst, int offset, const float* src, int count) {
  DlPoint* points = reinterpret_cast<DlPoint*>(dst + offset);
  for (int i = 0; i < count; i++) {
    points[i] = DlPoint(src[i * 2], src[i * 2 + 1]);
  }
}

void DlVertices::Builder::store_vertices(const DlPoint vertices[]) {
  FML_DCHECK(is_valid());
  FML_DCHECK(needs_vertices_);
  char* pod = reinterpret_cast<char*>(vertices_.get());
  size_t bytes = vertices_->vertex_count_ * sizeof(vertices[0]);
  memcpy(pod + vertices_->vertices_offset_, vertices, bytes);
  needs_vertices_ = false;
}

void DlVertices::Builder::store_vertices(const float vertices[]) {
  FML_DCHECK(is_valid());
  FML_DCHECK(needs_vertices_);
  char* pod = reinterpret_cast<char*>(vertices_.get());
  store_points(pod, vertices_->vertices_offset_, vertices,
               vertices_->vertex_count_);
  needs_vertices_ = false;
}

void DlVertices::Builder::store_texture_coordinates(const DlPoint coords[]) {
  FML_DCHECK(is_valid());
  FML_DCHECK(needs_texture_coords_);
  char* pod = reinterpret_cast<char*>(vertices_.get());
  size_t bytes = vertices_->vertex_count_ * sizeof(coords[0]);
  memcpy(pod + vertices_->texture_coordinates_offset_, coords, bytes);
  needs_texture_coords_ = false;
}

void DlVertices::Builder::store_texture_coordinates(const float coords[]) {
  FML_DCHECK(is_valid());
  FML_DCHECK(needs_texture_coords_);
  char* pod = reinterpret_cast<char*>(vertices_.get());
  store_points(pod, vertices_->texture_coordinates_offset_, coords,
               vertices_->vertex_count_);
  needs_texture_coords_ = false;
}

void DlVertices::Builder::store_colors(const DlColor colors[]) {
  FML_DCHECK(is_valid());
  FML_DCHECK(needs_colors_);
  char* pod = reinterpret_cast<char*>(vertices_.get());
  size_t bytes = vertices_->vertex_count_ * sizeof(colors[0]);
  memcpy(pod + vertices_->colors_offset_, colors, bytes);
  needs_colors_ = false;
}

void DlVertices::Builder::store_colors(const uint32_t colors[]) {
  FML_DCHECK(is_valid());
  FML_DCHECK(needs_colors_);
  char* pod = reinterpret_cast<char*>(vertices_.get());
  DlColor* dlcolors_ptr =
      reinterpret_cast<DlColor*>(pod + vertices_->colors_offset_);
  for (int i = 0; i < vertices_->vertex_count_; ++i) {
    *dlcolors_ptr++ = DlColor(colors[i]);
  }
  needs_colors_ = false;
}

void DlVertices::Builder::store_indices(const uint16_t indices[]) {
  FML_DCHECK(is_valid());
  FML_DCHECK(needs_indices_);
  char* pod = reinterpret_cast<char*>(vertices_.get());
  size_t bytes = vertices_->index_count_ * sizeof(indices[0]);
  memcpy(pod + vertices_->indices_offset_, indices, bytes);
  needs_indices_ = false;
}

void DlVertices::Builder::store_bounds(DlRect bounds) {
  vertices_->bounds_ = bounds;
  needs_bounds_ = false;
}

std::shared_ptr<DlVertices> DlVertices::Builder::build() {
  FML_DCHECK(is_valid());
  if (vertices_->vertex_count() <= 0) {
    // We set this to true in the constructor to make sure that they
    // call store_vertices() only once, but if there are no vertices
    // then we will not object to them never having stored any vertices
    needs_vertices_ = false;
  }
  FML_DCHECK(!needs_vertices_);
  FML_DCHECK(!needs_texture_coords_);
  FML_DCHECK(!needs_colors_);
  FML_DCHECK(!needs_indices_);

  if (needs_bounds_) {
    vertices_->bounds_ =
        compute_bounds(vertices_->vertex_data(), vertices_->vertex_count_);
  }

  return std::move(vertices_);
}

}  // namespace flutter
