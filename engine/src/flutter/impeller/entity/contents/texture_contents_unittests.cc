// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <array>
#include <cstring>

#include "fml/synchronization/count_down_latch.h"
#include "impeller/core/device_buffer.h"
#include "impeller/core/texture_descriptor.h"
#include "impeller/entity/contents/texture_contents.h"
#include "impeller/entity/entity_playground.h"
#include "impeller/renderer/blit_pass.h"
#include "impeller/renderer/command_queue.h"
#include "impeller/renderer/render_pass.h"
#include "third_party/googletest/googletest/include/gtest/gtest.h"

namespace impeller {
namespace testing {

#if defined(__FLT16_MANT_DIG__)
using EntityTest = EntityPlayground;

// Exercise the compiled shaders and their bindings. Include an out-of-gamut
// color, a highlight, a translucent edge and transparent black.
TEST_P(EntityTest, TextureColorTransformsPreserveExtendedRangeAndAlpha) {
  const auto context = GetContext();
  if (context->GetBackendType() == Context::BackendType::kOpenGLES) {
    GTEST_SKIP() << "RGBA16F framebuffer readback requires Metal or Vulkan.";
  }
  const auto allocator = context->GetResourceAllocator();
  using Pixels = std::array<_Float16, 16>;
  constexpr Pixels pixels{0.5,  0,    0,    1,   2, 2, 2, 1,
                          0.25, 0.25, 0.25, 0.5, 0, 0, 0, 0};
  struct Case {
    ColorSpace space;
    std::array<float, 3> red;
    float highlight;
    float edge;
  };
  constexpr Case cases[] = {
      {ColorSpace::kSRGB, {0.5f, 0, 0}, 2, 0.25f},
      {ColorSpace::kDisplayP3, {0.549f, -0.0932f, -0.0529f}, 2, 0.25f},
      {ColorSpace::kLinearDisplayP3,
       {0.8051f, -0.1561f, -0.0987f},
       1.3533f,
       0.3677f},
      {ColorSpace::kLinearP3Native, {0.7354f, 0, 0}, 1.3533f, 0.3677f},
      {ColorSpace::kLinearSRGB, {0.7354f, 0, 0}, 1.3533f, 0.3677f},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(static_cast<int>(test.space));
    TextureDescriptor desc;
    desc.size = {4, 1};
    desc.format = PixelFormat::kR16G16B16A16Float;
    desc.color_space = test.space;
    desc.storage_mode =
        context->GetBackendType() == Context::BackendType::kMetal
            ? StorageMode::kHostVisible
            : StorageMode::kDevicePrivate;
    auto texture = allocator->CreateTexture(desc);
    ASSERT_TRUE(texture);
    ASSERT_TRUE(texture->SetContents(
        reinterpret_cast<const uint8_t*>(pixels.data()), sizeof(pixels)));
    auto contents = TextureContents::MakeRect(Rect::MakeSize(desc.size));
    contents->SetSourceRect(Rect::MakeSize(desc.size));
    contents->SetTexture(texture);
    for (bool strict : {false, true}) {
      SCOPED_TRACE(strict);
      contents->SetStrictSourceRect(strict);
      auto target = RenderTargetAllocator(allocator).CreateOffscreen(
          *context, desc.size, 1, "Color transform",
          RenderTarget::kDefaultColorAttachmentConfig,
          RenderTarget::kDefaultStencilAttachmentConfig, nullptr, nullptr,
          desc.format);
      ASSERT_TRUE(target.IsValid());
      auto command = context->CreateCommandBuffer();
      ASSERT_TRUE(command);
      auto pass = command->CreateRenderPass(target);
      ASSERT_TRUE(pass);
      ASSERT_TRUE(contents->Render(GetContentContext(), {}, *pass));
      ASSERT_TRUE(pass->EncodeCommands());
      DeviceBufferDescriptor buffer_desc;
      buffer_desc.size = sizeof(Pixels);
      buffer_desc.storage_mode = StorageMode::kHostVisible;
      buffer_desc.readback = true;
      auto buffer = allocator->CreateBuffer(buffer_desc);
      ASSERT_TRUE(buffer);
      auto blit = command->CreateBlitPass();
      ASSERT_TRUE(blit);
      ASSERT_TRUE(blit->AddCopy(target.GetRenderTargetTexture(), buffer));
      ASSERT_TRUE(blit->EncodeCommands());
      auto latch = std::make_shared<fml::CountDownLatch>(1u);
      ASSERT_TRUE(context->GetCommandQueue()
                      ->Submit({command},
                               [latch](CommandBuffer::Status status) {
                                 EXPECT_EQ(status,
                                           CommandBuffer::Status::kCompleted);
                                 latch->CountDown();
                               })
                      .ok());
      latch->Wait();
      buffer->Invalidate();
      Pixels actual;
      ASSERT_NE(buffer->OnGetContents(), nullptr);
      std::memcpy(actual.data(), buffer->OnGetContents(), sizeof(actual));
      for (size_t i = 0; i < 3; ++i) {
        EXPECT_NEAR(static_cast<float>(actual[i]), test.red[i], 0.003f);
        EXPECT_NEAR(static_cast<float>(actual[4 + i]), test.highlight, 0.003f);
        EXPECT_NEAR(static_cast<float>(actual[8 + i]), test.edge, 0.003f);
        EXPECT_EQ(static_cast<float>(actual[12 + i]), 0);
      }
      EXPECT_EQ(static_cast<float>(actual[3]), 1);
      EXPECT_EQ(static_cast<float>(actual[7]), 1);
      EXPECT_EQ(static_cast<float>(actual[11]), 0.5f);
      EXPECT_EQ(static_cast<float>(actual[15]), 0);
    }
  }
}
#endif

}  // namespace testing
}  // namespace impeller
