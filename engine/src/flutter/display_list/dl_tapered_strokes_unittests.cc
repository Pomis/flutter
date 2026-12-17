// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/display_list/dl_vertices.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "gtest/gtest.h"

namespace flutter {
namespace testing {

TEST(DisplayListTaperedStrokes, OwnsInputAndComparesAllWords) {
  double data[] = {2,    1,          2, -1, 0xff112233, 3, 4,
                   0.25, 0x80445566, 1, 7,  8,          1, 0xaa000000};
  auto a = DlVertices::MakeTapered(data, 14, 0.5);
  auto b = DlVertices::MakeTapered(data, 14, 0.5);
  ASSERT_TRUE(a && b);
  ASSERT_TRUE(a->strokes());
  EXPECT_TRUE(*a == *b);
  EXPECT_EQ(a->strokes()->vertex_count, 28u);
  EXPECT_EQ(a->strokes()->index_count, 90u);
  EXPECT_EQ(a->stroke_length(), 14u);
  EXPECT_EQ(a->size(), sizeof(DlVertices) + sizeof(DlVertices::TaperedStrokes) +
                           sizeof(data));
  EXPECT_NEAR(a->GetBounds().GetLeft(), -0.41421356, 1e-6);
  EXPECT_NEAR(a->GetBounds().GetTop(), 0.58578644, 1e-6);
  EXPECT_EQ(a->GetBounds().GetRight(), 7.5f);
  EXPECT_EQ(a->GetBounds().GetBottom(), 9.5f);
  EXPECT_FALSE(*a == *DlVertices::MakeTapered(data, 14, 0.25));
  data[3] = 0.125;
  EXPECT_EQ(a->strokes()->input()[3], -1);
  EXPECT_FALSE(*a == *DlVertices::MakeTapered(data, 14, 0.5));
  auto empty = DlVertices::Builder(DlVertexMode::kTriangles, 0,
                                   DlVertices::Builder::kNone, 0)
                   .build();
  EXPECT_FALSE(empty->strokes());
  EXPECT_FALSE(*a == *empty);
  EXPECT_FALSE(*empty == *a);
}

TEST(DisplayListTaperedStrokes, RejectsInvalidInputBeforeDrawing) {
  double data[] = {1, 5, 6, 1, 0xffabcdef};
  EXPECT_FALSE(DlVertices::MakeTapered(nullptr, 5, 1));
  EXPECT_FALSE(DlVertices::MakeTapered(data, 0, 1));
  EXPECT_FALSE(DlVertices::MakeTapered(data, 4, 1));
  EXPECT_FALSE(DlVertices::MakeTapered(data, 5, 0));
  EXPECT_FALSE(DlVertices::MakeTapered(
      data, 5, std::numeric_limits<double>::infinity()));
  for (const double count : {0.0, -1.0, 0.5, 1.5, 2.0}) {
    data[0] = count;
    EXPECT_FALSE(DlVertices::MakeTapered(data, 5, 1));
  }
  data[0] = 1;
  for (auto& v : data) {
    double original = v;
    v = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(DlVertices::MakeTapered(data, 5, 1));
    v = original;
  }
  data[4] = -1;
  EXPECT_FALSE(DlVertices::MakeTapered(data, 5, 1));
  data[4] = 4294967296.0;
  EXPECT_FALSE(DlVertices::MakeTapered(data, 5, 1));
}

TEST(DisplayListTaperedStrokes, VignetteHatchMatchesExplicitSamples) {
  // A horizontal line through the middle with nonzero wobble. Each end
  // extends past the vignette, so the first and last samples use edge.
  const double line[] = {-17, 47,         42,  1,  0,   3,   -2,  80,
                         2,   0x80665544, 100, 80, 0.5, 0.5, 0.2, 0.25};
  std::vector<double> commands = {1, 4, 5, 0.5, 0xff778899};
  auto samples = commands;
  commands.insert(commands.end(), line, line + 16);
  samples.push_back(17);
  for (int i = -8; i <= 8; ++i) {
    // At 10px steps, distances 0..10 are full width. At distances of
    // 60px and beyond only the quarter-width edge remains.
    const double t = std::clamp((std::abs(i) - 1) / 5.0, 0.0, 1.0);
    const double width = 1 - 0.75 * t * t * (3 - 2 * t);
    samples.insert(samples.end(), {50.0 + 10 * i, 40, width, 0x80665544});
  }
  commands.insert(commands.end(), {1, 6, 8, 1, 0xff112233});
  samples.insert(samples.end(), {1, 6, 8, 1, 0xff112233});
  auto batch =
      DlVertices::MakeTapered(commands.data(), commands.size(), 0.25, 1);
  ASSERT_TRUE(batch);
  ASSERT_EQ(batch->stroke_length(), samples.size());
  for (size_t i = 0; i < samples.size(); ++i) {
    EXPECT_NEAR(batch->strokes()->input()[i], samples[i], 1e-14);
  }
  auto plain = DlVertices::MakeTapered(samples.data(), samples.size(), 0.25);
  ASSERT_TRUE(plain);
  EXPECT_EQ(batch->GetBounds(), plain->GetBounds());
  EXPECT_EQ(batch->strokes()->vertex_count, 100u);
  EXPECT_EQ(batch->strokes()->index_count, 396u);
}

TEST(DisplayListTaperedStrokes, RejectsInvalidVignetteHatches) {
  double line[] = {-17, 47,         42,  1,  0,   3,   -2,  80,
                   2,   0x80665544, 100, 80, 0.5, 0.5, 0.2, 0.25};
  EXPECT_FALSE(DlVertices::MakeTapered(line, 16, 0.25));
  EXPECT_FALSE(DlVertices::MakeTapered(line, 15, 0.25, 1));
  EXPECT_FALSE(DlVertices::MakeTapered(line, 16, 0.25, UINT32_MAX));
  std::vector<double> both(line, line + 16);
  both.insert(both.end(), line, line + 16);
  EXPECT_FALSE(DlVertices::MakeTapered(both.data(), 32, 0.25, 1));
  EXPECT_FALSE(DlVertices::MakeTapered(both.data(), 31, 0.25, 1));
  ASSERT_TRUE(DlVertices::MakeTapered(both.data(), 32, 0.25, 2));
  for (auto& value : line) {
    const auto old = value;
    value = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(DlVertices::MakeTapered(line, 16, 0.25, 1));
    value = old;
  }
  line[14] = 1.2;
  EXPECT_FALSE(DlVertices::MakeTapered(line, 16, 0.25, 1));
}

TEST(DisplayListTaperedStrokes, CountsCapsAcrossStrokeBoundaries) {
  // 4096 independent two-point strokes fill all 65536 vertex slots.
  std::vector<double> batch(4096 * 9, 1);
  for (size_t i = 0; i < batch.size(); i += 9) {
    batch[i] = 2;
  }
  auto full = DlVertices::MakeTapered(batch.data(), batch.size(), 0.5);
  ASSERT_TRUE(full);
  EXPECT_EQ(full->strokes()->vertex_count, 65536u);
  EXPECT_EQ(full->strokes()->index_count, 4096u * 54u);
  batch.insert(batch.end(), {1, 0, 0, 0.1, 0xffffffff});
  EXPECT_FALSE(DlVertices::MakeTapered(batch.data(), batch.size(), 0.5));
}

TEST(DisplayListTaperedStrokes, AcceptsLastAddressableVertex) {
  std::vector<double> points(1 + 4 * 16383, 1);
  points[0] = 16383;
  EXPECT_FALSE(DlVertices::MakeTapered(points.data(), points.size(), 1));
  points[0]--;
  auto full = DlVertices::MakeTapered(points.data(), points.size() - 4, 1);
  ASSERT_TRUE(full);
  EXPECT_EQ(full->strokes()->vertex_count, 65536u);
}

}  // namespace testing
}  // namespace flutter
