// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_LINUX_TESTING_MOCK_RENDERABLE_H_
#define FLUTTER_SHELL_PLATFORM_LINUX_TESTING_MOCK_RENDERABLE_H_

#include "flutter/shell/platform/linux/fl_renderable.h"

G_BEGIN_DECLS

G_DECLARE_FINAL_TYPE(FlMockRenderable,
                     fl_mock_renderable,
                     FL,
                     MOCK_RENDERABLE,
                     GObject)

// Called when the engine presents to the renderable, on the thread that it does
// that on.
typedef void (*FlMockRenderablePresentCallback)(FlMockRenderable* self,
                                                gpointer user_data);

FlMockRenderable* fl_mock_renderable_new();

void fl_mock_renderable_set_present_callback(
    FlMockRenderable* self,
    FlMockRenderablePresentCallback callback,
    gpointer user_data);

G_END_DECLS

#endif  // FLUTTER_SHELL_PLATFORM_LINUX_TESTING_MOCK_RENDERABLE_H_
