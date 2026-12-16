// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#if !SLIMPELLER

#include <utility>

#include "flutter/shell/platform/embedder/embedder_surface_metal_skia.h"

#include "flutter/fml/logging.h"
#include "flutter/shell/gpu/gpu_surface_metal_delegate.h"
#include "flutter/shell/platform/darwin/graphics/FlutterDarwinContextMetalSkia.h"
#include "third_party/skia/include/core/SkColorSpace.h"
#include "third_party/skia/include/gpu/ganesh/GrDirectContext.h"

FLUTTER_ASSERT_ARC

namespace flutter {

EmbedderSurfaceMetalSkia::EmbedderSurfaceMetalSkia(
    GPUMTLDeviceHandle device,
    GPUMTLCommandQueueHandle command_queue,
    MetalDispatchTable metal_dispatch_table,
    std::shared_ptr<EmbedderExternalViewEmbedder> external_view_embedder)
    : GPUSurfaceMetalDelegate(MTLRenderTargetType::kMTLTexture),
      metal_dispatch_table_(std::move(metal_dispatch_table)),
      external_view_embedder_(std::move(external_view_embedder)) {
  main_context_ =
      [FlutterDarwinContextMetalSkia createGrContext:(__bridge id<MTLDevice>)device
                                        commandQueue:(__bridge id<MTLCommandQueue>)command_queue];
  resource_context_ =
      [FlutterDarwinContextMetalSkia createGrContext:(__bridge id<MTLDevice>)device
                                        commandQueue:(__bridge id<MTLCommandQueue>)command_queue];
  valid_ = main_context_ && resource_context_;
}

EmbedderSurfaceMetalSkia::~EmbedderSurfaceMetalSkia() = default;

SkColorInfo EmbedderSurfaceMetalSkia::GetBackingStoreColorInfo(GrMTLPixelFormat format) {
  switch (format) {
    case MTLPixelFormatRGBA16Float:
      // Extended sRGB retains highlights and the UI's usual gamma-space blending.
      return {kRGBA_F16_SkColorType, kPremul_SkAlphaType, SkColorSpace::MakeSRGB()};
#if defined(FLUTTER_MACOS_SRGB_BACKING_STORES)
    case MTLPixelFormatBGRA8Unorm:
      // FlutterSurface uses sRGB on SDR displays. Without a destination color space,
      // Skia would draw linear Display P3 external textures without converting them.
      return {kBGRA_8888_SkColorType, kPremul_SkAlphaType, SkColorSpace::MakeSRGB()};
#endif
    case MTLPixelFormatRGBA8Unorm:
      return {kRGBA_8888_SkColorType, kPremul_SkAlphaType, nullptr};
    default:
      return {kBGRA_8888_SkColorType, kPremul_SkAlphaType, nullptr};
  }
}

bool EmbedderSurfaceMetalSkia::IsValid() const {
  return valid_;
}

std::unique_ptr<Surface> EmbedderSurfaceMetalSkia::CreateGPUSurface() API_AVAILABLE(ios(13.0)) {
  if (!IsValid()) {
    return nullptr;
  }

  const bool render_to_surface = !external_view_embedder_;
  auto surface = std::make_unique<GPUSurfaceMetalSkia>(this, main_context_, render_to_surface);

  if (!surface->IsValid()) {
    return nullptr;
  }

  return surface;
}

sk_sp<GrDirectContext> EmbedderSurfaceMetalSkia::CreateResourceContext() const {
  return resource_context_;
}

GPUCAMetalLayerHandle EmbedderSurfaceMetalSkia::GetCAMetalLayer(const DlISize& frame_info) const {
  FML_CHECK(false) << "Only rendering to MTLTexture is supported.";
  return nullptr;
}

bool EmbedderSurfaceMetalSkia::PresentDrawable(GrMTLHandle drawable) const {
  FML_CHECK(false) << "Only rendering to MTLTexture is supported.";
  return false;
}

GPUMTLTextureInfo EmbedderSurfaceMetalSkia::GetMTLTexture(const DlISize& frame_info) const {
  return metal_dispatch_table_.get_texture(frame_info);
}

bool EmbedderSurfaceMetalSkia::PresentTexture(GPUMTLTextureInfo texture) const {
  return metal_dispatch_table_.present(texture);
}

}  // namespace flutter

#endif  //  !SLIMPELLER
