// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/linux/fl_settings_portal.h"
#include "flutter/shell/platform/linux/testing/fl_test.h"
#include "flutter/testing/testing.h"

#include <gio/gio.h>
#include <glib.h>
#include <sys/socket.h>

#include "flutter/shell/platform/linux/testing/linux_test.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

class FlSettingsPortalTest : public flutter::testing::LinuxTest {
 protected:
  void SetUp() override {
    settings = g_variant_dict_new(nullptr);
    portal = FL_SETTINGS(fl_settings_portal_new_with_values(settings));
  }

  ~FlSettingsPortalTest() {
    g_clear_object(&portal);
    g_clear_pointer(&settings, g_variant_dict_unref);
  }

  GVariantDict* settings = nullptr;
  FlSettings* portal = nullptr;
};

TEST_F(FlSettingsPortalTest, ClockFormat) {
  EXPECT_EQ(fl_settings_get_clock_format(portal), FL_CLOCK_FORMAT_24H);

  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.interface::clock-format",
                              g_variant_new_string("24h"));
  EXPECT_EQ(fl_settings_get_clock_format(portal), FL_CLOCK_FORMAT_24H);

  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.interface::clock-format",
                              g_variant_new_string("12h"));
  EXPECT_EQ(fl_settings_get_clock_format(portal), FL_CLOCK_FORMAT_12H);

  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.interface::clock-format",
                              g_variant_new_string("unknown"));
  EXPECT_EQ(fl_settings_get_clock_format(portal), FL_CLOCK_FORMAT_24H);
}

TEST_F(FlSettingsPortalTest, ColorScheme) {
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_LIGHT);

  g_variant_dict_insert_value(settings,
                              "org.freedesktop.appearance::color-scheme",
                              g_variant_new_uint32(1));
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_DARK);

  g_variant_dict_insert_value(settings,
                              "org.freedesktop.appearance::color-scheme",
                              g_variant_new_uint32(2));
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_LIGHT);

  g_variant_dict_insert_value(settings,
                              "org.freedesktop.appearance::color-scheme",
                              g_variant_new_uint32(123));
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_LIGHT);

  // color-scheme takes precedence over gtk-theme
  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.interface::gtk-theme",
                              g_variant_new_string("Yaru-dark"));
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_LIGHT);
}

TEST_F(FlSettingsPortalTest, GtkTheme) {
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_LIGHT);

  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.interface::gtk-theme",
                              g_variant_new_string("Yaru-dark"));
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_DARK);

  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.interface::gtk-theme",
                              g_variant_new_string("Yaru"));
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_LIGHT);

  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.interface::gtk-theme",
                              g_variant_new_string("Adwaita"));
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_LIGHT);

  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.interface::gtk-theme",
                              g_variant_new_string("Adwaita-dark"));
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_DARK);

  // color-scheme takes precedence over gtk-theme
  g_variant_dict_insert_value(settings,
                              "org.freedesktop.appearance::color-scheme",
                              g_variant_new_uint32(2));
  EXPECT_EQ(fl_settings_get_color_scheme(portal), FL_COLOR_SCHEME_LIGHT);
}

TEST_F(FlSettingsPortalTest, EnableAnimations) {
  EXPECT_TRUE(fl_settings_get_enable_animations(portal));

  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.interface::enable-animations",
                              g_variant_new_boolean(false));
  EXPECT_FALSE(fl_settings_get_enable_animations(portal));
}

TEST_F(FlSettingsPortalTest, HighContrast) {
  EXPECT_FALSE(fl_settings_get_high_contrast(portal));

  g_variant_dict_insert_value(settings,
                              "org.gnome.desktop.a11y.interface::high-contrast",
                              g_variant_new_boolean(true));
  EXPECT_TRUE(fl_settings_get_high_contrast(portal));
}

TEST_F(FlSettingsPortalTest, TextScalingFactor) {
  EXPECT_EQ(fl_settings_get_text_scaling_factor(portal), 1.0);

  g_variant_dict_insert_value(
      settings, "org.gnome.desktop.interface::text-scaling-factor",
      g_variant_new_double(1.5));
  EXPECT_EQ(fl_settings_get_text_scaling_factor(portal), 1.5);
}

// A desktop portal that answers when it is told to.
//
// The portal is reached over a socket pair instead of the session bus, so these
// tests don't need a bus daemon.
class FlSettingsPortalReadTest : public flutter::testing::LinuxTest {
 protected:
  void SetUp() override {
    int fds[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds), 0);
    g_autofree gchar* guid = g_dbus_generate_guid();
    ConnectSocket(fds[0], guid,
                  static_cast<GDBusConnectionFlags>(
                      G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER |
                      G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_ALLOW_ANONYMOUS),
                  &server);
    ConnectSocket(fds[1], nullptr,
                  G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, &client);
    while ((server == nullptr || client == nullptr) && !HasFatalFailure()) {
      g_main_context_iteration(nullptr, TRUE);
    }
    ASSERT_FALSE(HasFatalFailure());

    static constexpr char kIntrospection[] =
        "<node>"
        "  <interface name='org.freedesktop.portal.Settings'>"
        "    <method name='Read'>"
        "      <arg type='s' direction='in'/>"
        "      <arg type='s' direction='in'/>"
        "      <arg type='v' direction='out'/>"
        "    </method>"
        "    <signal name='SettingChanged'>"
        "      <arg type='s'/>"
        "      <arg type='s'/>"
        "      <arg type='v'/>"
        "    </signal>"
        "  </interface>"
        "</node>";
    g_autoptr(GError) error = nullptr;
    g_autoptr(GDBusNodeInfo) node =
        g_dbus_node_info_new_for_xml(kIntrospection, &error);
    ASSERT_NE(node, nullptr) << error->message;
    static const GDBusInterfaceVTable vtable = {.method_call = MethodCall};
    ASSERT_NE(g_dbus_connection_register_object(server, kPath,
                                                node->interfaces[0], &vtable,
                                                this, nullptr, &error),
              0u)
        << error->message;

    proxy = g_dbus_proxy_new_sync(
        client, G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES, nullptr, nullptr,
        kPath, kInterface, nullptr, &error);
    ASSERT_NE(proxy, nullptr) << error->message;

    portal = fl_settings_portal_new();
    g_signal_connect_swapped(portal, "changed", G_CALLBACK(CountChange), this);
  }

  void TearDown() override {
    g_clear_object(&portal);
    g_clear_object(&proxy);
    g_clear_pointer(&reads, g_ptr_array_unref);
    g_clear_object(&client);
    g_clear_object(&server);
    LinuxTest::TearDown();
  }

  // Runs the main loop until the portal has been asked for @count settings.
  void WaitForReads(guint count) {
    while (reads->len < count) {
      g_main_context_iteration(nullptr, TRUE);
    }
  }

  // Runs the main loop until "changed" has been emitted @count times.
  void WaitForChanges(int count) {
    while (changes < count) {
      g_main_context_iteration(nullptr, TRUE);
    }
  }

  // Answers the read of @key with @value, or with the portal's error for a
  // setting it doesn't have if @value is %NULL.
  void Answer(const gchar* key, GVariant* value) {
    for (guint i = 0; i < reads->len; i++) {
      GDBusMethodInvocation* read =
          G_DBUS_METHOD_INVOCATION(g_ptr_array_index(reads, i));
      const gchar* read_key;
      g_variant_get(g_dbus_method_invocation_get_parameters(read), "(&s&s)",
                    nullptr, &read_key);
      if (g_strcmp0(read_key, key) != 0) {
        continue;
      }
      // Both return functions take the array's reference.
      g_ptr_array_steal_index(reads, i);
      if (value != nullptr) {
        // The portal wraps the value in a variant twice.
        g_dbus_method_invocation_return_value(
            read, g_variant_new("(v)", g_variant_new_variant(value)));
      } else {
        g_dbus_method_invocation_return_dbus_error(
            read, "org.freedesktop.portal.Error.NotFound",
            "Requested setting not found");
      }
      return;
    }
    FAIL() << "No read is waiting for " << key;
  }

  static constexpr char kPath[] = "/org/freedesktop/portal/desktop";
  static constexpr char kInterface[] = "org.freedesktop.portal.Settings";

  GDBusConnection* server = nullptr;
  GDBusConnection* client = nullptr;
  GDBusProxy* proxy = nullptr;
  FlSettingsPortal* portal = nullptr;

  // The reads that the portal hasn't answered.
  GPtrArray* reads = g_ptr_array_new_with_free_func(g_object_unref);

  // The number of times "changed" was emitted.
  int changes = 0;

 private:
  static void ConnectSocket(int fd,
                            const gchar* guid,
                            GDBusConnectionFlags flags,
                            GDBusConnection** connection) {
    g_autoptr(GError) error = nullptr;
    g_autoptr(GSocket) socket = g_socket_new_from_fd(fd, &error);
    ASSERT_NE(socket, nullptr) << error->message;
    g_autoptr(GSocketConnection) stream =
        g_socket_connection_factory_create_connection(socket);
    g_dbus_connection_new(
        G_IO_STREAM(stream), guid, flags, nullptr, nullptr,
        [](GObject* object, GAsyncResult* result, gpointer user_data) {
          g_autoptr(GError) error = nullptr;
          GDBusConnection* connection =
              g_dbus_connection_new_finish(result, &error);
          ASSERT_NE(connection, nullptr) << error->message;
          *static_cast<GDBusConnection**>(user_data) = connection;
        },
        connection);
  }

  static void MethodCall(GDBusConnection* connection,
                         const gchar* sender,
                         const gchar* object_path,
                         const gchar* interface_name,
                         const gchar* method_name,
                         GVariant* parameters,
                         GDBusMethodInvocation* invocation,
                         gpointer user_data) {
    FlSettingsPortalReadTest* self =
        static_cast<FlSettingsPortalReadTest*>(user_data);
    g_ptr_array_add(self->reads, invocation);
  }

  static void CountChange(FlSettingsPortalReadTest* self) { self->changes++; }
};

// Starting must not wait for the portal, which can take seconds to answer.
TEST_F(FlSettingsPortalReadTest, DefaultsUntilAnswered) {
  fl_settings_portal_start_with_proxy(portal, proxy);

  // Every setting is asked for before any of them is answered.
  WaitForReads(6);
  EXPECT_EQ(changes, 0);
  FlSettings* settings = FL_SETTINGS(portal);
  EXPECT_EQ(fl_settings_get_clock_format(settings), FL_CLOCK_FORMAT_24H);
  EXPECT_EQ(fl_settings_get_color_scheme(settings), FL_COLOR_SCHEME_LIGHT);
  EXPECT_TRUE(fl_settings_get_enable_animations(settings));
  EXPECT_FALSE(fl_settings_get_high_contrast(settings));
  EXPECT_EQ(fl_settings_get_text_scaling_factor(settings), 1.0);

  Answer("color-scheme", g_variant_new_uint32(1));
  WaitForChanges(1);
  EXPECT_EQ(fl_settings_get_color_scheme(settings), FL_COLOR_SCHEME_DARK);
  EXPECT_EQ(fl_settings_get_text_scaling_factor(settings), 1.0);

  Answer("text-scaling-factor", g_variant_new_double(1.5));
  WaitForChanges(2);
  EXPECT_EQ(fl_settings_get_text_scaling_factor(settings), 1.5);
}

// A setting the portal doesn't have keeps its default value.
TEST_F(FlSettingsPortalReadTest, MissingSetting) {
  fl_settings_portal_start_with_proxy(portal, proxy);
  WaitForReads(6);

  // The missing setting is logged as a critical, and the tests are run with
  // G_DEBUG=fatal-criticals.
  GLogLevelFlags fatal_log_levels =
      g_log_set_always_fatal(static_cast<GLogLevelFlags>(G_LOG_LEVEL_ERROR));
  Answer("color-scheme", nullptr);
  Answer("clock-format", g_variant_new_string("12h"));
  WaitForChanges(1);
  g_log_set_always_fatal(fatal_log_levels);

  FlSettings* settings = FL_SETTINGS(portal);
  EXPECT_EQ(fl_settings_get_color_scheme(settings), FL_COLOR_SCHEME_LIGHT);
  EXPECT_EQ(fl_settings_get_clock_format(settings), FL_CLOCK_FORMAT_12H);
}

// A change that arrives while a read waits is newer than the read's answer.
TEST_F(FlSettingsPortalReadTest, ChangeBeforeAnswer) {
  fl_settings_portal_start_with_proxy(portal, proxy);
  WaitForReads(6);

  g_autoptr(GError) error = nullptr;
  ASSERT_TRUE(g_dbus_connection_emit_signal(
      server, nullptr, kPath, kInterface, "SettingChanged",
      g_variant_new("(ssv)", "org.freedesktop.appearance", "color-scheme",
                    g_variant_new_uint32(1)),
      &error))
      << error->message;
  WaitForChanges(1);
  FlSettings* settings = FL_SETTINGS(portal);
  EXPECT_EQ(fl_settings_get_color_scheme(settings), FL_COLOR_SCHEME_DARK);

  // The clock format is answered last, so its change shows that the color
  // scheme's answer has been handled.
  Answer("color-scheme", g_variant_new_uint32(0));
  Answer("clock-format", g_variant_new_string("12h"));
  WaitForChanges(2);
  EXPECT_EQ(fl_settings_get_clock_format(settings), FL_CLOCK_FORMAT_12H);
  EXPECT_EQ(fl_settings_get_color_scheme(settings), FL_COLOR_SCHEME_DARK);
}

// An engine can shut down while the portal still hasn't answered.
TEST_F(FlSettingsPortalReadTest, DisposeBeforeAnswer) {
  fl_settings_portal_start_with_proxy(portal, proxy);
  WaitForReads(6);

  gpointer weak_portal = portal;
  g_object_add_weak_pointer(G_OBJECT(portal), &weak_portal);
  g_clear_object(&portal);
  EXPECT_EQ(weak_portal, nullptr);

  Answer("color-scheme", g_variant_new_uint32(1));
  while (g_main_context_iteration(nullptr, FALSE)) {
  }
  EXPECT_EQ(changes, 0);
}
