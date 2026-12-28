// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/linux/testing/mock_renderable.h"

struct _FlMockRenderable {
  GObject parent_instance;

  FlMockRenderablePresentCallback present_callback;
  gpointer present_callback_user_data;
};

static void mock_renderable_iface_init(FlRenderableInterface* iface);

G_DEFINE_TYPE_WITH_CODE(FlMockRenderable,
                        fl_mock_renderable,
                        g_object_get_type(),
                        G_IMPLEMENT_INTERFACE(fl_renderable_get_type(),
                                              mock_renderable_iface_init))

static void mock_renderable_present_layers(FlRenderable* renderable,
                                           const FlutterLayer** layers,
                                           size_t layers_count) {
  FlMockRenderable* self = FL_MOCK_RENDERABLE(renderable);
  if (self->present_callback != nullptr) {
    self->present_callback(self, self->present_callback_user_data);
  }
}

static void mock_renderable_iface_init(FlRenderableInterface* iface) {
  iface->present_layers = mock_renderable_present_layers;
}

static void fl_mock_renderable_class_init(FlMockRenderableClass* klass) {}

static void fl_mock_renderable_init(FlMockRenderable* self) {}

// Creates a sub renderable.
FlMockRenderable* fl_mock_renderable_new() {
  return FL_MOCK_RENDERABLE(
      g_object_new(fl_mock_renderable_get_type(), nullptr));
}

void fl_mock_renderable_set_present_callback(
    FlMockRenderable* self,
    FlMockRenderablePresentCallback callback,
    gpointer user_data) {
  g_return_if_fail(FL_IS_MOCK_RENDERABLE(self));
  self->present_callback = callback;
  self->present_callback_user_data = user_data;
}
