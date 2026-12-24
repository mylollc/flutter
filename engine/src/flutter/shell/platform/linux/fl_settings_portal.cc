// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/linux/fl_settings_portal.h"

#include <gio/gio.h>
#include <glib.h>

#include "flutter/shell/platform/linux/fl_gnome_settings.h"

static constexpr char kPortalName[] = "org.freedesktop.portal.Desktop";
static constexpr char kPortalPath[] = "/org/freedesktop/portal/desktop";
static constexpr char kPortalSettings[] = "org.freedesktop.portal.Settings";

struct FlSetting {
  const gchar* ns;
  const gchar* key;
  const GVariantType* type;
};

static constexpr char kXdgAppearance[] = "org.freedesktop.appearance";
static const FlSetting kColorScheme = {
    kXdgAppearance,
    "color-scheme",
    G_VARIANT_TYPE_UINT32,
};

static constexpr char kGnomeA11yInterface[] =
    "org.gnome.desktop.a11y.interface";
static const FlSetting kHighContrast = {
    kGnomeA11yInterface,
    "high-contrast",
    G_VARIANT_TYPE_BOOLEAN,
};

static constexpr char kGnomeDesktopInterface[] = "org.gnome.desktop.interface";
static const FlSetting kClockFormat = {
    kGnomeDesktopInterface,
    "clock-format",
    G_VARIANT_TYPE_STRING,
};
static const FlSetting kEnableAnimations = {
    kGnomeDesktopInterface,
    "enable-animations",
    G_VARIANT_TYPE_BOOLEAN,
};
static const FlSetting kGtkTheme = {
    kGnomeDesktopInterface,
    "gtk-theme",
    G_VARIANT_TYPE_STRING,
};
static const FlSetting kTextScalingFactor = {
    kGnomeDesktopInterface,
    "text-scaling-factor",
    G_VARIANT_TYPE_DOUBLE,
};

static const FlSetting kAllSettings[] = {
    kClockFormat, kColorScheme,  kEnableAnimations,
    kGtkTheme,    kHighContrast, kTextScalingFactor,
};

static constexpr char kClockFormat12Hour[] = "12h";
static constexpr char kGtkThemeDarkSuffix[] = "-dark";

typedef enum {
  COLOR_SCHEME_DEFAULT,
  COLOR_SCHEME_PREFER_DARK,
  COLOR_SCHEME_PREFER_LIGHT
} ColorScheme;

struct _FlSettingsPortal {
  GObject parent_instance;

  GDBusProxy* dbus_proxy;
  GVariantDict* values;

  // Settings to use when the portal can't be reached, or %NULL.
  FlSettings* fallback;

  // Cancelled when this object is disposed, so an answer that arrives later
  // doesn't touch it.
  GCancellable* cancellable;
};

// A setting the portal has been asked for and hasn't answered yet.
struct FlSettingRead {
  // Not a reference: only valid if the read wasn't cancelled.
  FlSettingsPortal* portal;
  const FlSetting* setting;
};

static void fl_settings_portal_iface_init(FlSettingsInterface* iface);

G_DEFINE_TYPE_WITH_CODE(FlSettingsPortal,
                        fl_settings_portal,
                        G_TYPE_OBJECT,
                        G_IMPLEMENT_INTERFACE(fl_settings_get_type(),
                                              fl_settings_portal_iface_init))

static gchar* format_key(const FlSetting* setting) {
  return g_strconcat(setting->ns, "::", setting->key, nullptr);
}

static gboolean get_value(FlSettingsPortal* portal,
                          const FlSetting* setting,
                          GVariant** value) {
  g_autofree const gchar* key = format_key(setting);
  *value = g_variant_dict_lookup_value(portal->values, key, setting->type);
  return *value != nullptr;
}

static void set_value(FlSettingsPortal* portal,
                      const FlSetting* setting,
                      GVariant* value) {
  g_autofree const gchar* key = format_key(setting);

  // ignore redundant changes from multiple XDG desktop portal backends
  g_autoptr(GVariant) old_value =
      g_variant_dict_lookup_value(portal->values, key, nullptr);
  if (old_value != nullptr && value != nullptr &&
      g_variant_equal(old_value, value)) {
    return;
  }

  g_variant_dict_insert_value(portal->values, key, value);
  fl_settings_emit_changed(FL_SETTINGS(portal));
}

// Called when the portal answers a read made in settings_portal_read.
static void settings_portal_read_cb(GObject* object,
                                    GAsyncResult* result,
                                    gpointer user_data) {
  g_autofree FlSettingRead* read = static_cast<FlSettingRead*>(user_data);

  g_autoptr(GError) error = nullptr;
  g_autoptr(GVariant) response =
      g_dbus_proxy_call_finish(G_DBUS_PROXY(object), result, &error);
  if (response == nullptr) {
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
      // The FlSettingsPortal is gone.
      return;
    }

    if (g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN)) {
      g_debug("XDG desktop portal unavailable: %s", error->message);
      return;
    }

    if (g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD)) {
      g_debug("XDG desktop portal settings unavailable: %s", error->message);
      return;
    }

    g_critical("Failed to read XDG desktop portal settings: %s",
               error->message);
    return;
  }

  // If the setting changed while the read was waiting, SettingChanged has
  // already delivered a newer value.
  g_autofree gchar* key = format_key(read->setting);
  if (g_variant_dict_contains(read->portal->values, key)) {
    return;
  }

  g_autoptr(GVariant) child = nullptr;
  g_variant_get(response, "(v)", &child);
  g_autoptr(GVariant) value = nullptr;
  g_variant_get(child, "v", &value);
  set_value(read->portal, read->setting, value);
}

// Asks the portal for a setting, without waiting for the answer.
//
// There is no timeout, as nothing waits for the answer: a portal that is slow
// to start or to answer still has its settings applied when they arrive.
//
// Based on
// https://gitlab.gnome.org/GNOME/Initiatives/-/wikis/Dark-Style-Preference#other
static void settings_portal_read(FlSettingsPortal* self,
                                 const FlSetting* setting) {
  FlSettingRead* read = g_new0(FlSettingRead, 1);
  read->portal = self;
  read->setting = setting;
  g_dbus_proxy_call(self->dbus_proxy, "Read",
                    g_variant_new("(ss)", setting->ns, setting->key),
                    G_DBUS_CALL_FLAGS_NONE, G_MAXINT, self->cancellable,
                    settings_portal_read_cb, read);
}

static void settings_portal_changed_cb(GDBusProxy* proxy,
                                       const char* sender_name,
                                       const char* signal_name,
                                       GVariant* parameters,
                                       gpointer user_data) {
  FlSettingsPortal* portal = FL_SETTINGS_PORTAL(user_data);
  if (g_strcmp0(signal_name, "SettingChanged")) {
    return;
  }

  FlSetting setting;
  g_autoptr(GVariant) value = nullptr;
  g_variant_get(parameters, "(&s&sv)", &setting.ns, &setting.key, &value);
  set_value(portal, &setting, value);
}

static FlClockFormat fl_settings_portal_get_clock_format(FlSettings* settings) {
  FlSettingsPortal* self = FL_SETTINGS_PORTAL(settings);

  if (self->fallback != nullptr) {
    return fl_settings_get_clock_format(self->fallback);
  }

  FlClockFormat clock_format = FL_CLOCK_FORMAT_24H;

  g_autoptr(GVariant) value = nullptr;
  if (get_value(self, &kClockFormat, &value)) {
    const gchar* clock_format_str = g_variant_get_string(value, nullptr);
    if (g_strcmp0(clock_format_str, kClockFormat12Hour) == 0) {
      clock_format = FL_CLOCK_FORMAT_12H;
    }
  }

  return clock_format;
}

static FlColorScheme fl_settings_portal_get_color_scheme(FlSettings* settings) {
  FlSettingsPortal* self = FL_SETTINGS_PORTAL(settings);

  if (self->fallback != nullptr) {
    return fl_settings_get_color_scheme(self->fallback);
  }

  FlColorScheme color_scheme = FL_COLOR_SCHEME_LIGHT;

  g_autoptr(GVariant) value = nullptr;
  if (get_value(self, &kColorScheme, &value)) {
    if (g_variant_get_uint32(value) == COLOR_SCHEME_PREFER_DARK) {
      color_scheme = FL_COLOR_SCHEME_DARK;
    }
  } else if (get_value(self, &kGtkTheme, &value)) {
    const gchar* gtk_theme_str = g_variant_get_string(value, nullptr);
    if (g_str_has_suffix(gtk_theme_str, kGtkThemeDarkSuffix)) {
      color_scheme = FL_COLOR_SCHEME_DARK;
    }
  }

  return color_scheme;
}

static gboolean fl_settings_portal_get_enable_animations(FlSettings* settings) {
  FlSettingsPortal* self = FL_SETTINGS_PORTAL(settings);

  if (self->fallback != nullptr) {
    return fl_settings_get_enable_animations(self->fallback);
  }

  gboolean enable_animations = true;

  g_autoptr(GVariant) value = nullptr;
  if (get_value(self, &kEnableAnimations, &value)) {
    enable_animations = g_variant_get_boolean(value);
  }

  return enable_animations;
}

static gboolean fl_settings_portal_get_high_contrast(FlSettings* settings) {
  FlSettingsPortal* self = FL_SETTINGS_PORTAL(settings);

  if (self->fallback != nullptr) {
    return fl_settings_get_high_contrast(self->fallback);
  }

  gboolean high_contrast = false;

  g_autoptr(GVariant) value = nullptr;
  if (get_value(self, &kHighContrast, &value)) {
    high_contrast = g_variant_get_boolean(value);
  }

  return high_contrast;
}

static gdouble fl_settings_portal_get_text_scaling_factor(
    FlSettings* settings) {
  FlSettingsPortal* self = FL_SETTINGS_PORTAL(settings);

  if (self->fallback != nullptr) {
    return fl_settings_get_text_scaling_factor(self->fallback);
  }

  gdouble scaling_factor = 1.0;

  g_autoptr(GVariant) value = nullptr;
  if (get_value(self, &kTextScalingFactor, &value)) {
    scaling_factor = g_variant_get_double(value);
  }

  return scaling_factor;
}

static void fl_settings_portal_dispose(GObject* object) {
  FlSettingsPortal* self = FL_SETTINGS_PORTAL(object);

  g_cancellable_cancel(self->cancellable);
  g_clear_object(&self->cancellable);
  g_clear_object(&self->dbus_proxy);
  g_clear_object(&self->fallback);
  g_clear_pointer(&self->values, g_variant_dict_unref);

  G_OBJECT_CLASS(fl_settings_portal_parent_class)->dispose(object);
}

static void fl_settings_portal_class_init(FlSettingsPortalClass* klass) {
  GObjectClass* object_class = G_OBJECT_CLASS(klass);
  object_class->dispose = fl_settings_portal_dispose;
}

static void fl_settings_portal_iface_init(FlSettingsInterface* iface) {
  iface->get_clock_format = fl_settings_portal_get_clock_format;
  iface->get_color_scheme = fl_settings_portal_get_color_scheme;
  iface->get_enable_animations = fl_settings_portal_get_enable_animations;
  iface->get_high_contrast = fl_settings_portal_get_high_contrast;
  iface->get_text_scaling_factor = fl_settings_portal_get_text_scaling_factor;
}

static void fl_settings_portal_init(FlSettingsPortal* self) {
  self->cancellable = g_cancellable_new();
}

// Called when the proxy created in fl_settings_portal_start is ready.
static void settings_portal_proxy_cb(GObject* object,
                                     GAsyncResult* result,
                                     gpointer user_data) {
  g_autoptr(GError) error = nullptr;
  g_autoptr(GDBusProxy) proxy =
      g_dbus_proxy_new_for_bus_finish(result, &error);
  if (proxy == nullptr) {
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
      // The FlSettingsPortal is gone.
      return;
    }

    g_debug("XDG desktop portal settings unavailable: %s", error->message);
    FlSettingsPortal* self = FL_SETTINGS_PORTAL(user_data);
    self->fallback = fl_gnome_settings_new();
    g_signal_connect_object(self->fallback, "changed",
                            G_CALLBACK(fl_settings_emit_changed), self,
                            G_CONNECT_SWAPPED);
    fl_settings_emit_changed(FL_SETTINGS(self));
    return;
  }

  fl_settings_portal_start_with_proxy(FL_SETTINGS_PORTAL(user_data), proxy);
}

FlSettingsPortal* fl_settings_portal_new() {
  g_autoptr(GVariantDict) values = g_variant_dict_new(nullptr);
  return fl_settings_portal_new_with_values(values);
}

FlSettingsPortal* fl_settings_portal_new_with_values(GVariantDict* values) {
  g_return_val_if_fail(values != nullptr, nullptr);
  FlSettingsPortal* portal =
      FL_SETTINGS_PORTAL(g_object_new(fl_settings_portal_get_type(), nullptr));
  portal->values = g_variant_dict_ref(values);
  return portal;
}

void fl_settings_portal_start(FlSettingsPortal* self) {
  g_return_if_fail(FL_IS_SETTINGS_PORTAL(self));

  // The portal's properties aren't used, so don't wait for them.
  g_dbus_proxy_new_for_bus(G_BUS_TYPE_SESSION,
                           G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES, nullptr,
                           kPortalName, kPortalPath, kPortalSettings,
                           self->cancellable, settings_portal_proxy_cb, self);
}

void fl_settings_portal_start_with_proxy(FlSettingsPortal* self,
                                         GDBusProxy* proxy) {
  g_return_if_fail(FL_IS_SETTINGS_PORTAL(self));
  g_return_if_fail(G_IS_DBUS_PROXY(proxy));
  g_return_if_fail(self->dbus_proxy == nullptr);

  self->dbus_proxy = G_DBUS_PROXY(g_object_ref(proxy));

  // Connected before the settings are read, so a change that arrives while a
  // read waits isn't missed.
  g_signal_connect_object(self->dbus_proxy, "g-signal",
                          G_CALLBACK(settings_portal_changed_cb), self,
                          static_cast<GConnectFlags>(0));

  for (const FlSetting& setting : kAllSettings) {
    settings_portal_read(self, &setting);
  }
}
