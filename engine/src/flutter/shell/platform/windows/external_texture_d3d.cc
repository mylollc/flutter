// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/windows/external_texture_d3d.h"

#include <d3d11_1.h>
#include <wrl/client.h>

#include "flutter/fml/logging.h"
#include "flutter/shell/platform/embedder/embedder_struct_macros.h"

namespace flutter {

ExternalTextureD3d::ExternalTextureD3d(
    FlutterDesktopGpuSurfaceType type,
    const FlutterDesktopGpuSurfaceTextureCallback texture_callback,
    void* user_data,
    egl::Manager* egl_manager,
    std::shared_ptr<egl::ProcTable> gl)
    : type_(type),
      texture_callback_(texture_callback),
      user_data_(user_data),
      egl_manager_(egl_manager),
      gl_(std::move(gl)) {}

ExternalTextureD3d::~ExternalTextureD3d() {
  ReleaseImage();

  if (gl_texture_ != 0) {
    gl_->DeleteTextures(1, &gl_texture_);
  }
}

bool ExternalTextureD3d::PopulateTexture(size_t width,
                                         size_t height,
                                         FlutterOpenGLTexture* opengl_texture) {
  const FlutterDesktopGpuSurfaceDescriptor* descriptor =
      texture_callback_(width, height, user_data_);

  if (!descriptor) {
    ReleaseImage();
    return false;
  }
  // The release callback can invalidate the descriptor as well as its
  // handle. Capture the visible bounds before returning ownership.
  const auto visible_width = SAFE_ACCESS(descriptor, visible_width, 0);
  const auto visible_height = SAFE_ACCESS(descriptor, visible_height, 0);
  const bool ready = CreateOrUpdateTexture(descriptor);
  if (auto release = SAFE_ACCESS(descriptor, release_callback, nullptr)) {
    release(SAFE_ACCESS(descriptor, release_context, nullptr));
  }
  if (!ready) {
    return false;
  }

  // Populate the texture object used by the engine.
  opengl_texture->target = GL_TEXTURE_2D;
  opengl_texture->name = gl_texture_;
  opengl_texture->format = is_rgba16float_ ? GL_RGBA16F_EXT : GL_RGBA8_OES;
  opengl_texture->destruction_callback = nullptr;
  opengl_texture->user_data = nullptr;
  opengl_texture->width = visible_width;
  opengl_texture->height = visible_height;

  return true;
}

void ExternalTextureD3d::ReleaseImage() {
  last_surface_handle_ = nullptr;
  is_rgba16float_ = false;
  if (egl_surface_ != EGL_NO_SURFACE) {
    eglReleaseTexImage(egl_manager_->egl_display(), egl_surface_,
                       EGL_BACK_BUFFER);
    eglDestroySurface(egl_manager_->egl_display(), egl_surface_);
    egl_surface_ = EGL_NO_SURFACE;
  }
}

bool ExternalTextureD3d::CreateOrUpdateTexture(
    const FlutterDesktopGpuSurfaceDescriptor* descriptor) {
  auto handle = SAFE_ACCESS(descriptor, handle, nullptr);
  if (!handle || !egl_manager_) {
    ReleaseImage();
    return false;
  }

  if (handle == last_surface_handle_) {
    return true;
  }
  ReleaseImage();

  if (gl_texture_ == 0) {
    gl_->GenTextures(1, &gl_texture_);

    gl_->BindTexture(GL_TEXTURE_2D, gl_texture_);
    gl_->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl_->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl_->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl_->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  } else {
    gl_->BindTexture(GL_TEXTURE_2D, gl_texture_);
  }

  // Open each new shared resource just once. The ANGLE client-buffer
  // extension accepts both BGRA8 and RGBA16F textures on its own device.
  // Its pbuffer retains the COM reference so the temporary can be released.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> shared_texture;
  ID3D11Texture2D* texture = nullptr;
  if (type_ == kFlutterDesktopGpuSurfaceTypeD3d11Texture2D) {
    texture = static_cast<ID3D11Texture2D*>(handle);
  } else {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    if (egl_manager_->GetDevice(&device)) {
      const HRESULT result =
          device->OpenSharedResource(handle, IID_PPV_ARGS(&shared_texture));
      if (FAILED(result)) {
        // Newer producers can provide an NT handle, which needs D3D11.1.
        Microsoft::WRL::ComPtr<ID3D11Device1> device1;
        if (SUCCEEDED(device.As(&device1)) &&
            FAILED(device1->OpenSharedResource1(
                handle, IID_PPV_ARGS(&shared_texture)))) {
          shared_texture.Reset();
        }
      }
      texture = shared_texture.Get();
    }
  }
  if (texture) {
    D3D11_TEXTURE2D_DESC desc = {};
    texture->GetDesc(&desc);
    is_rgba16float_ = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  }

  const EGLint attributes[] = {
      EGL_WIDTH,
      static_cast<EGLint>(SAFE_ACCESS(descriptor, width, 0)),
      EGL_HEIGHT,
      static_cast<EGLint>(SAFE_ACCESS(descriptor, height, 0)),
      EGL_TEXTURE_TARGET,
      EGL_TEXTURE_2D,
      EGL_TEXTURE_FORMAT,
      EGL_TEXTURE_RGBA,
      EGL_NONE};

  if (texture) {
    egl_surface_ = egl_manager_->CreateSurfaceFromHandle(
        EGL_D3D_TEXTURE_ANGLE, texture, attributes, is_rgba16float_);
  }
  // Preserve ANGLE's handle import path for drivers that cannot import
  // the D3D texture directly.
  if (egl_surface_ == EGL_NO_SURFACE &&
      type_ == kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle) {
    if (texture) {
      ::eglGetError();
    }
    egl_surface_ = egl_manager_->CreateSurfaceFromHandle(
        EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE, handle, attributes,
        is_rgba16float_);
  }
  if (egl_surface_ == EGL_NO_SURFACE) {
    FML_LOG(ERROR) << "CreateSurfaceFromHandle failed: eglError=0x" << std::hex
                   << ::eglGetError();
    return false;
  }
  EGLDisplay display = egl_manager_->egl_display();
  if (::eglBindTexImage(display, egl_surface_, EGL_BACK_BUFFER) == EGL_FALSE) {
    FML_LOG(ERROR) << "eglBindTexImage failed: eglError=0x" << std::hex
                   << ::eglGetError();
    ::eglDestroySurface(display, egl_surface_);
    egl_surface_ = EGL_NO_SURFACE;
    return false;
  }

  // Only cache a successful bind. A dropped frame or transient EGL failure
  // must allow the very same handle to be imported again.
  last_surface_handle_ = handle;
  return true;
}

}  // namespace flutter
