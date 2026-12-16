// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_WINDOWS_COMPOSITOR_OPENGL_H_
#define FLUTTER_SHELL_PLATFORM_WINDOWS_COMPOSITOR_OPENGL_H_

#include <array>
#include <memory>

#include "flutter/fml/macros.h"
#include "flutter/impeller/renderer/backend/gles/proc_table_gles.h"
#include "flutter/shell/platform/embedder/embedder.h"
#include "flutter/shell/platform/windows/compositor.h"
#include "flutter/shell/platform/windows/flutter_windows_engine.h"

namespace flutter {

// Enables the Flutter engine to render content on Windows using OpenGL.
class CompositorOpenGL : public Compositor {
 public:
  CompositorOpenGL(FlutterWindowsEngine* engine,
                   impeller::ProcTableGLES::Resolver resolver,
                   bool enable_impeller);
  ~CompositorOpenGL() override;

  /// |Compositor|
  bool CreateBackingStore(const FlutterBackingStoreConfig& config,
                          FlutterBackingStore* result) override;

  /// |Compositor|
  bool CollectBackingStore(const FlutterBackingStore* store) override;

  /// |Compositor|
  bool Present(FlutterWindowsView* view,
               const FlutterLayer** layers,
               size_t layers_count) override;

 private:
  // The Flutter engine that manages the views to render.
  FlutterWindowsEngine* engine_;

  struct TextureFormat {
    // The format passed to the engine using `FlutterOpenGLFramebuffer.target`.
    uint32_t sized_format = 0;
    // The external format (pixel layout) passed to `glTexImage2D`.
    uint32_t general_format = 0;
    // The internal format passed to `glTexImage2D`. OpenGL ES 2.0 requires it
    // to equal `general_format`, and only OpenGL ES 3.0 accepts `sized_format`.
    uint32_t internal_format = 0;
    // GL_HALF_FLOAT on ES 3 or GL_HALF_FLOAT_OES on ES 2 for HDR.
    uint32_t pixel_type = GL_UNSIGNED_BYTE;
  };

  // The compositor initializes itself lazily once |CreateBackingStore| is
  // called. True if initialization completed successfully.
  bool is_initialized_ = false;

  // Function used to resolve GLES functions.
  impeller::ProcTableGLES::Resolver resolver_ = nullptr;

  // Table of resolved GLES functions. Null until the compositor is initialized.
  std::unique_ptr<impeller::ProcTableGLES> gl_ = nullptr;

  // The OpenGL texture format for backing stores. Invalid value until
  // the compositor is initialized.
  TextureFormat format_;

  // Whether the Impeller rendering backend is enabled.
  bool enable_impeller_ = false;

  // Whether the OpenGL context supports implicit MSAA.
  bool supports_implicit_msaa_ = false;

  // Whether the OpenGL context supports offscreen MSAA.
  bool supports_offscreen_msaa_ = false;

  // The present pass of the F16 path. Skia composites the UI into the F16
  // backing store in gamma-encoded sRGB (embedder.cc tags it sRGB on
  // Windows), so text and translucent fills blend exactly as on the 8-bit
  // surface. The window surface is scRGB, which is linear with 1.0 = 80 nits,
  // so presenting draws the backing store through a shader that applies the
  // sRGB EOTF (extended to values above 1.0 for HDR content) and scales by the
  // display's SDR white level / 80 nits: UI white lands at the same
  // brightness as every other app's white, and HDR highlights keep their
  // headroom above it. Zero until first used; the program failing to build
  // falls back to the plain blit.
  uint32_t present_program_ = 0;
  uint32_t present_vertex_array_ = 0;
  int32_t present_scale_location_ = -1;
  bool present_program_failed_ = false;

  // The ES 2 context needs the OES vertex array entry point. Sampler
  // objects are only available on ES 3.
  PFNGLBINDVERTEXARRAYPROC bind_vertex_array_ = nullptr;
  PFNGLBINDSAMPLERPROC bind_sampler_ = nullptr;

  // Cache per monitor so views on separate displays don't force Windows
  // display configuration queries on every frame. The Windows SDR content
  // brightness slider sends no window message, so refresh once a second.
  struct WhiteLevel {
    HMONITOR monitor = nullptr;
    float scale = 1.0f;
    uint64_t read_ms = 0;
  };
  std::array<WhiteLevel, 4> white_levels_ = {};

  // Initialize the compositor. This must run on the raster thread.
  bool Initialize();

  // Builds |present_program_|. Returns false (and sets
  // |present_program_failed_|) when the shaders do not compile or link.
  bool EnsurePresentProgram();

  // Draws the sRGB backing texture into the linear scRGB window surface.
  void DrawF16(GLuint texture, GLsizei width, GLsizei height, float scale);

  // SDR white level of |hwnd|'s monitor divided by 80 nits when the monitor
  // has Windows HDR on; 1.0 otherwise (HDR off, automatic colour management
  // on an SDR display, or a display without advanced colour).
  float SdrWhiteScale(HWND hwnd);

  // Clear the view's surface and removes any previously presented layers.
  bool Clear(FlutterWindowsView* view);

  FML_DISALLOW_COPY_AND_ASSIGN(CompositorOpenGL);
};

}  // namespace flutter

#endif  // FLUTTER_SHELL_PLATFORM_WINDOWS_COMPOSITOR_OPENGL_H_
