// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/testing/testing.h"
#include "impeller/core/buffer_view.h"

namespace impeller {
namespace testing {

TEST(BufferViewTest, Empty) {
  BufferView buffer_view;
  EXPECT_FALSE(buffer_view);
}

TEST(BufferViewTest, TakeRaw) {
  DeviceBuffer* buffer = reinterpret_cast<DeviceBuffer*>(0xcafebabe);
  BufferView buffer_view(buffer, {0, 123});
  EXPECT_TRUE(buffer_view);
  std::shared_ptr<const DeviceBuffer> taken = buffer_view.TakeBuffer();
  EXPECT_FALSE(taken);
  EXPECT_EQ(buffer_view.GetBuffer(), buffer);
}

TEST(BufferViewTest, SlicesRelativeToArenaAndRejectsOversizeRanges) {
  auto* buffer = reinterpret_cast<DeviceBuffer*>(0xcafebabe);
  BufferView allocation(buffer, {128, 96});
  auto indices = allocation.Slice(64, 32);
  EXPECT_EQ(indices.GetBuffer(), buffer);
  EXPECT_EQ(indices.GetRange(), Range(192, 32));
  EXPECT_FALSE(indices.TakeBuffer());
  EXPECT_FALSE(allocation.Slice(97, 0));
  EXPECT_FALSE(allocation.Slice(64, 33));
  EXPECT_FALSE(allocation.Slice(1, static_cast<size_t>(-1)));
  EXPECT_EQ(allocation.GetRange(), Range(128, 96));
}

TEST(BufferViewTest, SlicesKeepOneOffAllocationAlive) {
  auto owner = std::make_shared<int>(0);
  std::weak_ptr<int> weak = owner;
  BufferView allocation(
      std::shared_ptr<const DeviceBuffer>(
          owner, reinterpret_cast<const DeviceBuffer*>(owner.get())),
      {0, 96});
  auto vertices = allocation.Slice(0, 64);
  auto indices = allocation.Slice(64, 32);
  owner.reset();
  allocation = {};
  EXPECT_FALSE(weak.expired());
  vertices = {};
  EXPECT_FALSE(weak.expired());
  indices = {};
  EXPECT_TRUE(weak.expired());
}

}  // namespace testing
}  // namespace impeller
