// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/tessellator/tapered_strokes.h"

#include <algorithm>
#include <limits>
#include <random>
#include <vector>

#include "flutter/display_list/dl_vertices.h"
#include "gtest/gtest.h"

namespace impeller {
namespace testing {

TEST(TaperedStrokesTest, ShadedHatchCarriesInkAndKeepsEndpoints) {
  // Three equal middle samples. Unlit margins borrow their nearest ink
  // but must keep zero width, even if a previous line left values there.
  const double input[] = {
      2,   0, 0, 0,   1,   0,   0,    1,    1,   1, 0, 3,   0,   0,   1,
      1,   0, 1, 3,   0.4, 0.5, 0.5,  0.25, 128, 2, 3, 0.4, 0.5, 0.5, 0.25,
      128, 3, 3, 0.4, 0.5, 0.5, 0.25, 128,  4,   3, 0, 0,   1,   1,   0,
  };
  double out[21];
  ASSERT_EQ(InternalFlutter_ShadedHatchV1(input, 45, 1, 3, true, out, 21), 4);
  EXPECT_EQ(out[0], 4);
  EXPECT_EQ(out[1], 0);
  EXPECT_EQ(out[3], 0);
  EXPECT_EQ(out[4], 0x80bf8080);
  EXPECT_DOUBLE_EQ(out[7], 0.4625);
  EXPECT_EQ(out[9], 3);
  EXPECT_EQ(out[13], 4);
  EXPECT_EQ(out[15], 0);
  EXPECT_EQ(out[16], out[4]);
  ASSERT_EQ(InternalFlutter_ShadedHatchV1(input, 45, 1, 3, false, out, 21), 5);
  EXPECT_EQ(out[9], 2);
}

TEST(TaperedStrokesTest, ShadedHatchValidatesBuffersAndLighting) {
  double input[24] = {};
  double out[9];
  auto run = [&](uint32_t length, uint32_t first, uint32_t last, uint32_t cap) {
    return InternalFlutter_ShadedHatchV1(input, length, first, last, true, out,
                                         cap);
  };
  EXPECT_EQ(run(24, 0, 1, 9), 0);
  EXPECT_EQ(run(23, 0, 1, 9), -1);
  EXPECT_EQ(run(24, 1, 0, 9), -1);
  EXPECT_EQ(run(24, 0, 2, 9), -1);
  EXPECT_EQ(run(24, 0, 1, 8), -1);
  EXPECT_EQ(run(10 + 7 * 242, 0, 1, UINT32_MAX), -1);
  for (auto& value : input) {
    value = std::numeric_limits<double>::quiet_NaN();
    EXPECT_EQ(run(24, 0, 1, 9), -1);
    value = 0;
  }
  input[16] = 256;
  EXPECT_EQ(run(24, 0, 1, 9), -1);
}

TEST(TaperedStrokesTest, ShadedCapsCoverageAndSeparateStrokes) {
  const double input[] = {2,    1,          2, -1, 0xff112233, 3, 2,
                          0.25, 0x80445566, 1, 7,  8,          1, 0xaa000000};
  float positions[56];
  uint32_t colors[28];
  uint16_t indices[90];
  ASSERT_TRUE(InternalFlutter_TaperedStrokesV1(input, 14, 0.5, positions,
                                               colors, 28, indices, 90));
  EXPECT_EQ(positions[0], 0.5f);
  EXPECT_EQ(positions[1], 3.5f);
  EXPECT_EQ(positions[11], 2.5f);
  EXPECT_EQ(positions[24], 3.5f);
  EXPECT_EQ(colors[1], 0x00112233u);
  EXPECT_EQ(colors[5], 0xff112233u);
  EXPECT_EQ(colors[9], 0x55445566u);
  EXPECT_EQ(colors[13], 0x00445566u);
  EXPECT_EQ(positions[32], 6.5f);
  EXPECT_EQ(positions[48], 7.5f);
  for (int i = 0; i < 90; i++) {
    EXPECT_EQ(indices[i] < 16, i < 54);
    EXPECT_LT(indices[i], 28);
  }
}

TEST(TaperedStrokesTest, RejectsInvalidBatchesAndShortBuffers) {
  double input[] = {1, 0, 0, 1, 0xffffffff};
  float positions[24];
  uint32_t colors[12];
  uint16_t indices[36];
  auto run = [&](uint32_t length, double feather, uint32_t vertices,
                 uint32_t count) {
    return InternalFlutter_TaperedStrokesV1(input, length, feather, positions,
                                            colors, vertices, indices, count);
  };
  EXPECT_FALSE(run(4, 1, 12, 36));
  EXPECT_FALSE(run(5, 0, 12, 36));
  EXPECT_FALSE(run(5, 1, 11, 36));
  EXPECT_FALSE(run(5, 1, 12, 35));
  EXPECT_FALSE(run(5, 1, 65537, 36));
  EXPECT_FALSE(run(5, 1, 12, 37));
  EXPECT_TRUE(run(5, 1, 12, 36));
  for (auto& value : input) {
    const auto saved = value;
    value = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(run(5, 1, 12, 36));
    value = saved;
  }
}

TEST(TaperedStrokesTest, LastIndexFitsExactly) {
  constexpr uint32_t n = 16382;
  std::vector<double> input(n * 4 + 1, 1);
  input[0] = n;
  std::vector<float> positions(65536 * 2);
  std::vector<uint32_t> colors(65536);
  std::vector<uint16_t> indices((n + 1) * 18);
  ASSERT_TRUE(InternalFlutter_TaperedStrokesV1(
      input.data(), input.size(), 0.5, positions.data(), colors.data(),
      colors.size(), indices.data(), indices.size()));
  EXPECT_EQ(indices[indices.size() - 2], 65535);
}

TEST(TaperedStrokesTest, MatchRoundedBounds) {
  std::mt19937 rng(1808);
  std::uniform_real_distribution<double> random(-400, 400);
  for (int batch = 0; batch < 1000; batch++) {
    std::vector<double> data;
    const double feather = 0.0001 + std::abs(random(rng)) / 120;
    const int count = 1 + rng() % 48;
    for (int k = 0; k < count; k++) {
      const int n = 1 + rng() % 22;
      data.push_back(n);
      for (int i = 0; i < n; i++) {
        // Include coincident points and collapsed tangents.
        const double x = i % 7 == 1 ? data[data.size() - 4] : random(rng);
        const double y = i % 7 == 1 ? data[data.size() - 3] : random(rng);
        data.insert(data.end(), {x, y, random(rng) / 100, 0x993377cc});
      }
    }
    auto mesh =
        flutter::DlVertices::MakeTapered(data.data(), data.size(), feather);
    ASSERT_TRUE(mesh);
    const auto* strokes = mesh->strokes();
    std::vector<float> positions(2 * strokes->vertex_count);
    std::vector<uint32_t> colors(strokes->vertex_count);
    std::vector<uint16_t> indices(strokes->index_count);
    ASSERT_TRUE(InternalFlutter_TaperedStrokesV1(
        data.data(), data.size(), feather, positions.data(), colors.data(),
        colors.size(), indices.data(), indices.size()));
    float left = positions[0], right = left, top = positions[1], bottom = top;
    for (size_t i = 0; i < positions.size(); i += 2) {
      left = std::min(left, positions[i]);
      right = std::max(right, positions[i]);
      top = std::min(top, positions[i + 1]);
      bottom = std::max(bottom, positions[i + 1]);
    }
    ASSERT_EQ(mesh->GetBounds(),
              flutter::DlRect::MakeLTRB(left, top, right, bottom));
  }
}

}  // namespace testing
}  // namespace impeller
