// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/linux/fl_compositor_hdr.h"

#include "flutter/shell/platform/linux/testing/linux_test.h"
#include "gtest/gtest.h"

class FlCompositorHdrTest : public flutter::testing::LinuxTest {};

// Without a Wayland subsurface there must be a clean SDR fallback.
TEST_F(FlCompositorHdrTest, NewReturnsNullWithoutSubsurface) {
  EXPECT_EQ(fl_compositor_hdr_new(engine, gdk_display_get_default(), nullptr),
            nullptr);
}

// Until (unless) an output image description is read, the headroom is
// exactly 1.0 — SDR. Application code divides by this value.
TEST_F(FlCompositorHdrTest, HeadroomDefaultsToSdr) {
  g_autoptr(FlCompositorHDR) compositor =
      FL_COMPOSITOR_HDR(g_object_new(fl_compositor_hdr_get_type(), nullptr));

  EXPECT_EQ(fl_compositor_hdr_get_headroom_milli(compositor), 1000);
}

// The signal FlView relays as "display-headroom-changed" is registered on
// the type.
TEST_F(FlCompositorHdrTest, HeadroomChangedSignalRegistered) {
  g_autoptr(FlCompositorHDR) compositor =
      FL_COMPOSITOR_HDR(g_object_new(fl_compositor_hdr_get_type(), nullptr));

  EXPECT_NE(g_signal_lookup("headroom-changed", G_OBJECT_TYPE(compositor)), 0u);
}

// A detached presenter must not issue a Wayland or GL call.
TEST_F(FlCompositorHdrTest, PresentLayersWithoutSetupIsSafe) {
  g_autoptr(FlCompositorHDR) compositor =
      FL_COMPOSITOR_HDR(g_object_new(fl_compositor_hdr_get_type(), nullptr));

  EXPECT_FALSE(fl_compositor_hdr_present_layers(compositor, nullptr, 0, 1));
}

// Dispose of a bare instance — no GL context, no Wayland objects, no ring —
// must not crash. This is the exact path a construction failure takes
// (fl_compositor_hdr_new unrefs on setup failure), and the window-close
// teardown regression class: GL/EGL entry points must never be dispatched
// without a proven-current context.
TEST_F(FlCompositorHdrTest, DisposeWithoutSetupIsSafe) {
  FlCompositorHDR* compositor =
      FL_COMPOSITOR_HDR(g_object_new(fl_compositor_hdr_get_type(), nullptr));

  g_object_unref(compositor);
}
