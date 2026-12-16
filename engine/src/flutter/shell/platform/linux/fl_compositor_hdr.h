// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_LINUX_FL_COMPOSITOR_HDR_H_
#define FLUTTER_SHELL_PLATFORM_LINUX_FL_COMPOSITOR_HDR_H_

#include <gtk/gtk.h>

#include "flutter/shell/platform/embedder/embedder.h"
#include "flutter/shell/platform/linux/fl_framebuffer.h"
#include "flutter/shell/platform/linux/fl_subsurface.h"
#include "flutter/shell/platform/linux/public/flutter_linux/fl_engine.h"

G_BEGIN_DECLS

G_DECLARE_FINAL_TYPE(FlCompositorHDR,
                     fl_compositor_hdr,
                     FL,
                     COMPOSITOR_HDR,
                     GObject)

// Opt-in Wayland presentation for Skia's linear F16 backing stores. The
// renderer owns the subsurface, its position and resize synchronization.
// The presenter draws directly to an F16 DMA-BUF and tags it with the output's
// color description. Returns NULL if HDR presentation is unavailable.
FlCompositorHDR* fl_compositor_hdr_new(FlEngine* engine,
                                       GdkDisplay* display,
                                       FlSubsurface* subsurface);

// Called by the GTK thread under the renderer's frame mutex to detach (NULL)
// or replace a subsurface when GTK recreates its parent window.
void fl_compositor_hdr_set_subsurface(FlCompositorHDR* compositor,
                                      FlSubsurface* subsurface);

// Draw and commit a frame on the raster thread under the frame mutex. Returns
// FALSE if the compositor has no free buffer or the surface is unavailable.
gboolean fl_compositor_hdr_present_layers(FlCompositorHDR* compositor,
                                          const FlutterLayer** layers,
                                          size_t layers_count,
                                          gint scale);

// On persistent import failure, draw the F16 layers to the SDR EGL window
// instead. Both calls run on the raster thread under the frame mutex.
gboolean fl_compositor_hdr_uses_sdr(FlCompositorHDR* compositor);
void fl_compositor_hdr_composite_sdr(FlCompositorHDR* compositor,
                                     const FlutterLayer** layers,
                                     size_t layers_count,
                                     FlFramebuffer* framebuffer);

// Display peak divided by SDR reference white, in thousandths (1000 = SDR).
gint fl_compositor_hdr_get_headroom_milli(FlCompositorHDR* compositor);

G_END_DECLS

#endif  // FLUTTER_SHELL_PLATFORM_LINUX_FL_COMPOSITOR_HDR_H_
