// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/display_list/image/dl_image_skia.h"
#include "flutter/shell/platform/android/image_lru.h"
#include "gtest/gtest.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkImage.h"

namespace flutter {
namespace testing {

static sk_sp<DlImage> MakeImage() {
  SkBitmap bitmap;
  bitmap.allocN32Pixels(1, 1);
  bitmap.eraseColor(SK_ColorBLACK);
  return DlImageSkia::Make(SkImages::RasterFromBitmap(bitmap));
}

TEST(ImageLRU, CanStoreSingleImage) {
  auto image = MakeImage();
  ImageLRU image_lru;

  EXPECT_EQ(image_lru.FindImage(1), nullptr);

  image_lru.AddImage(image, 1);

  EXPECT_EQ(image_lru.FindImage(1), image);
}

TEST(ImageLRU, ReplacingColorSpaceInvalidatesPreviousDescriptor) {
  ImageLRU image_lru;
  auto image = MakeImage();
  auto replacement = MakeImage();
  ASSERT_TRUE(image);
  ASSERT_TRUE(replacement);
  image_lru.AddImage(image, 1, 2);
  EXPECT_EQ(image_lru.FindImage(1, 0), nullptr);
  EXPECT_EQ(image_lru.FindImage(1, 2), image);
  EXPECT_EQ(image_lru.AddImage(replacement, 1, 0), 0u);
  EXPECT_EQ(image_lru.FindImage(1, 2), nullptr);
  EXPECT_EQ(image_lru.FindImage(1, 0), replacement);
}

TEST(ImageLRU, EvictsLRU) {
  auto image = MakeImage();
  ImageLRU image_lru;

  // Fill up the cache, nothing is removed
  for (auto i = 0u; i < kImageReaderSwapchainSize; i++) {
    EXPECT_EQ(image_lru.AddImage(image, i + 1), 0u);
  }
  // Confirm each image is in the cache. This should keep the LRU
  // order the same.
  for (auto i = 0u; i < kImageReaderSwapchainSize; i++) {
    EXPECT_EQ(image_lru.FindImage(i + 1), image);
  }

  // Insert new image and verify least recently used was removed.
  EXPECT_EQ(image_lru.AddImage(image, 100), 1u);
}

TEST(ImageLRU, CanClear) {
  auto image = MakeImage();
  ImageLRU image_lru;

  // Fill up the cache, nothing is removed
  for (auto i = 0u; i < kImageReaderSwapchainSize; i++) {
    EXPECT_EQ(image_lru.AddImage(image, i + 1), 0u);
  }
  image_lru.Clear();

  // Expect no cache entries.
  for (auto i = 0u; i < kImageReaderSwapchainSize; i++) {
    EXPECT_EQ(image_lru.FindImage(i + 1), nullptr);
  }
}

}  // namespace testing
}  // namespace flutter
