// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/windows/external_texture_d3d.h"

#include <d3d11.h>
#include <wrl/client.h>

#include "flutter/shell/platform/windows/egl/manager.h"
#include "flutter/shell/platform/windows/egl/proc_table.h"
#include "gtest/gtest.h"

namespace flutter {
namespace testing {
namespace {

struct TextureParams {
  FlutterDesktopGpuSurfaceType type;
  DXGI_FORMAT format;
};

class ExternalTextureD3dTest : public ::testing::TestWithParam<TextureParams> {
 protected:
  void SetUp() override {
    manager_ = egl::Manager::Create(egl::GpuPreference::NoPreference,
                                    /*allow_inverted_surface=*/false,
                                    std::nullopt, /*prefer_hdr=*/true);
    ASSERT_NE(manager_, nullptr);
    ASSERT_TRUE(manager_->render_context()->MakeCurrent());
  }

  void TearDown() override {
    if (manager_) {
      EXPECT_TRUE(manager_->render_context()->ClearCurrent());
    }
  }

  std::unique_ptr<egl::Manager> manager_;
};

INSTANTIATE_TEST_SUITE_P(
    DirectAndShared,
    ExternalTextureD3dTest,
    ::testing::Values(
        TextureParams{kFlutterDesktopGpuSurfaceTypeD3d11Texture2D,
                      DXGI_FORMAT_R16G16B16A16_FLOAT},
        TextureParams{kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle,
                      DXGI_FORMAT_R16G16B16A16_FLOAT},
        TextureParams{kFlutterDesktopGpuSurfaceTypeD3d11Texture2D,
                      DXGI_FORMAT_R8G8B8A8_UNORM},
        TextureParams{kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle,
                      DXGI_FORMAT_B8G8R8A8_UNORM}));

// Import an actual Direct3D resource through ANGLE. This checks the EGL config,
// GL format and texture lifetime together, including reuse after a missing
// frame.
TEST_P(ExternalTextureD3dTest, ImportsReusesAndRebinds) {
  const auto [type, format] = GetParam();
  const bool f16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  const GLenum gl_format = f16 ? GL_RGBA16F_EXT : GL_RGBA8_OES;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  ASSERT_TRUE(manager_->GetDevice(&device));
  if (f16 && device->GetFeatureLevel() < D3D_FEATURE_LEVEL_10_0) {
    GTEST_SKIP() << "D3D feature level lacks RGBA16F surface support";
  }
  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = 64;
  desc.Height = 48;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.SampleDesc.Count = 1;
  desc.Format = format;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  if (type == kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle) {
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
  }
  Microsoft::WRL::ComPtr<ID3D11Texture2D> source;
  ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &source)));

  FlutterDesktopGpuSurfaceDescriptor surface = {};
  surface.struct_size = sizeof(surface);
  surface.width = surface.visible_width = desc.Width;
  surface.height = surface.visible_height = desc.Height;
  surface.handle = source.Get();
  if (type == kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle) {
    Microsoft::WRL::ComPtr<IDXGIResource> resource;
    ASSERT_TRUE(SUCCEEDED(source.As(&resource)));
    ASSERT_TRUE(SUCCEEDED(resource->GetSharedHandle(&surface.handle)));
  }

  int releases = 0;
  surface.release_context = &releases;
  surface.release_callback = [](void* context) {
    ++*static_cast<int*>(context);
  };
  auto* frame = &surface;
  auto gl = egl::ProcTable::Create();
  ASSERT_NE(gl, nullptr);
  ExternalTextureD3d external_texture(
      type,
      [](size_t, size_t,
         void* data) -> const FlutterDesktopGpuSurfaceDescriptor* {
        return *static_cast<FlutterDesktopGpuSurfaceDescriptor**>(data);
      },
      &frame, manager_.get(), gl);

  FlutterOpenGLTexture texture = {};
  ASSERT_TRUE(external_texture.PopulateTexture(64, 48, &texture));
  EXPECT_EQ(texture.format, gl_format);
  EXPECT_EQ(texture.width, 64u);
  EXPECT_EQ(texture.height, 48u);
  EXPECT_NE(texture.name, 0u);
  const auto name = texture.name;
  ASSERT_TRUE(external_texture.PopulateTexture(64, 48, &texture));
  EXPECT_EQ(texture.name, name);
  EXPECT_EQ(releases, 2);

  frame = nullptr;
  EXPECT_FALSE(external_texture.PopulateTexture(64, 48, &texture));
  frame = &surface;
  ASSERT_TRUE(external_texture.PopulateTexture(64, 48, &texture));
  EXPECT_EQ(texture.format, gl_format);
  EXPECT_EQ(releases, 3);
}

}  // namespace
}  // namespace testing
}  // namespace flutter
