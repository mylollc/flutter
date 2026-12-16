// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/image_lru.h"

#include <algorithm>
#include <utility>

namespace flutter {

sk_sp<flutter::DlImage> ImageLRU::FindImage(
    std::optional<HardwareBufferKey> key,
    int color_space) {
  if (!key.has_value()) {
    return nullptr;
  }
  for (auto it = images_.begin(); it != images_.end(); ++it) {
    if (it->key == *key && it->color_space == color_space) {
      // Move to front without repeatedly retaining and releasing the images.
      if (it != images_.begin()) {
        Data hit = std::move(*it);
        std::move_backward(images_.begin(), it, it + 1);
        images_.front() = std::move(hit);
      }
      return images_.front().value;
    }
  }
  return nullptr;
}

HardwareBufferKey ImageLRU::AddImage(const sk_sp<flutter::DlImage>& image,
                                     HardwareBufferKey key,
                                     int color_space) {
  // Replace an old descriptor for this same buffer without evicting another
  // image or asking the GL caller to erase its new EGL image for this key.
  auto slot = std::find_if(images_.begin(), images_.end(),
                           [key](const Data& data) { return data.key == key; });
  HardwareBufferKey evicted = 0;
  if (slot == images_.end()) {
    slot = images_.end() - 1;
    evicted = slot->key;
  }
  std::move_backward(images_.begin(), slot, slot + 1);
  images_.front() =
      Data{.key = key, .value = image, .color_space = color_space};
  return evicted;
}

void ImageLRU::Clear() {
  for (size_t i = 0u; i < kImageReaderSwapchainSize; i++) {
    images_[i] = Data{.key = 0u, .value = nullptr};
  }
}

}  // namespace flutter
