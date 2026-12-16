// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/entity/contents/filters/inputs/texture_filter_input.h"

#include <utility>

#include "impeller/core/formats.h"
#include "impeller/entity/contents/texture_contents.h"

namespace impeller {

TextureFilterInput::TextureFilterInput(std::shared_ptr<Texture> texture,
                                       Matrix local_transform)
    : texture_(std::move(texture)), local_transform_(local_transform) {}

TextureFilterInput::~TextureFilterInput() = default;

std::optional<Snapshot> TextureFilterInput::GetSnapshot(
    std::string_view label,
    const ContentContext& renderer,
    const Entity& entity,
    std::optional<Rect> coverage_limit,
    int32_t mip_count) const {
  // Direct texture inputs (including tiled fills) bypass TextureContents.
  // Convert tagged inputs once at native resolution, without changing the
  // tile bounds or baking the caller's transform into the filter input.
  if (!converted_ &&
      texture_->GetTextureDescriptor().color_space != ColorSpace::kSRGB) {
    auto rect = Rect::MakeSize(texture_->GetSize());
    auto contents = TextureContents::MakeRect(rect);
    contents->SetSourceRect(rect);
    contents->SetTexture(texture_);
    auto converted = contents->Contents::RenderToSnapshot(
        renderer, Entity(),
        {.msaa_enabled = false,
         .mip_count = static_cast<int32_t>(texture_->GetMipCount()),
         .label = label,
         .coverage_expansion = 0});
    if (!converted) {
      return std::nullopt;
    }
    converted_ = std::move(converted->texture);
  }
  auto snapshot = Snapshot{.texture = converted_ ? converted_ : texture_,
                           .transform = GetTransform(entity)};
  if (snapshot.texture->GetMipCount() > 1) {
    snapshot.sampler_descriptor.label = "TextureFilterInput Trilinear Sampler";
    snapshot.sampler_descriptor.mip_filter = MipFilter::kLinear;
  }
  return snapshot;
}

std::optional<Rect> TextureFilterInput::GetCoverage(
    const Entity& entity) const {
  return Rect::MakeSize(texture_->GetSize())
      .TransformBounds(GetTransform(entity));
}

Matrix TextureFilterInput::GetLocalTransform(const Entity& entity) const {
  return local_transform_;
}

}  // namespace impeller
