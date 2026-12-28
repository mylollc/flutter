// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/linux/fl_socket_accessible.h"

// The accessible object of an #FlView. Its only child is the accessible tree
// from Flutter.
//
// The child is handed over as an object, not embedded through an AtkSocket and
// an AtkPlug. Those link two trees by the address that a process has on the
// accessibility bus, for trees that are in different processes. That address
// changes when the accessibility bus restarts, and a request for the plug's
// position calls back over the bus into this process while it waits.

struct _FlSocketAccessible {
  GtkContainerAccessible parent;

  // Accessible tree from Flutter.
  AtkObject* child;
};

G_DEFINE_TYPE(FlSocketAccessible,
              fl_socket_accessible,
              GTK_TYPE_CONTAINER_ACCESSIBLE)

// Implements AtkObject::ref_child.
static AtkObject* fl_socket_accessible_ref_child(AtkObject* object, int i) {
  FlSocketAccessible* self = FL_SOCKET_ACCESSIBLE(object);

  if (i != 0 || self->child == nullptr) {
    return nullptr;
  }

  return ATK_OBJECT(g_object_ref(self->child));
}

// Implements AtkObject::get_n_children.
static int fl_socket_accessible_get_n_children(AtkObject* object) {
  FlSocketAccessible* self = FL_SOCKET_ACCESSIBLE(object);
  return self->child != nullptr ? 1 : 0;
}

static void fl_socket_accessible_dispose(GObject* object) {
  FlSocketAccessible* self = FL_SOCKET_ACCESSIBLE(object);

  g_clear_object(&self->child);

  G_OBJECT_CLASS(fl_socket_accessible_parent_class)->dispose(object);
}

static void fl_socket_accessible_class_init(FlSocketAccessibleClass* klass) {
  GObjectClass* object_class = G_OBJECT_CLASS(klass);
  object_class->dispose = fl_socket_accessible_dispose;

  AtkObjectClass* atk_class = ATK_OBJECT_CLASS(klass);
  atk_class->get_n_children = fl_socket_accessible_get_n_children;
  atk_class->ref_child = fl_socket_accessible_ref_child;
}

static void fl_socket_accessible_init(FlSocketAccessible* self) {}

void fl_socket_accessible_embed(FlSocketAccessible* self, AtkObject* child) {
  g_return_if_fail(FL_IS_SOCKET_ACCESSIBLE(self));
  g_return_if_fail(ATK_IS_OBJECT(child));

  g_set_object(&self->child, child);
  atk_object_set_parent(child, ATK_OBJECT(self));
}
