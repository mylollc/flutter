// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_SHELL_PLATFORM_LINUX_FL_SETTINGS_PORTAL_H_
#define FLUTTER_SHELL_PLATFORM_LINUX_FL_SETTINGS_PORTAL_H_

#include <gio/gio.h>

#include "flutter/shell/platform/linux/fl_settings.h"

G_BEGIN_DECLS

G_DECLARE_FINAL_TYPE(FlSettingsPortal,
                     fl_settings_portal,
                     FL,
                     SETTINGS_PORTAL,
                     GObject);

/**
 * FlSettingsPortal:
 * #FlSettingsPortal reads settings from the XDG desktop portal.
 *
 * The portal is a separate process that can take seconds to start or to answer,
 * so it is never waited for: each setting has its default value until the
 * portal answers, and then #FlSettings::changed is emitted.
 *
 * If the portal can't be reached the GNOME desktop settings are used instead.
 */

/**
 * fl_settings_portal_new:
 *
 * Creates a new settings portal instance.
 *
 * Returns: a new #FlSettingsPortal.
 */
FlSettingsPortal* fl_settings_portal_new();

/**
 * fl_settings_portal_new_with_values:
 * @values: (nullable): a #GVariantDict.
 *
 * Creates a new settings portal instance with initial values for testing.
 *
 * Returns: a new #FlSettingsPortal.
 */
FlSettingsPortal* fl_settings_portal_new_with_values(GVariantDict* values);

/**
 * fl_settings_portal_start:
 * @portal: an #FlSettingsPortal.
 *
 * Connects to the desktop portal, reads the current settings and starts
 * monitoring for changes. Returns immediately; the settings are applied from
 * the main loop as they arrive.
 */
void fl_settings_portal_start(FlSettingsPortal* portal);

/**
 * fl_settings_portal_start_with_proxy:
 * @portal: an #FlSettingsPortal.
 * @proxy: a #GDBusProxy for the org.freedesktop.portal.Settings interface.
 *
 * Does the work of fl_settings_portal_start() with a proxy that is already
 * connected. Used by fl_settings_portal_start() and for testing.
 */
void fl_settings_portal_start_with_proxy(FlSettingsPortal* portal,
                                         GDBusProxy* proxy);

G_END_DECLS

#endif  // FLUTTER_SHELL_PLATFORM_LINUX_FL_SETTINGS_PORTAL_H_
