// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/linux/fl_compositor_hdr.h"

#include <epoxy/egl.h>
#include <epoxy/gl.h>

#include <fcntl.h>
#include <gbm.h>
#include <gdk/gdkwayland.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "flutter/shell/platform/linux/fl_engine_private.h"
#include "flutter/shell/platform/linux/fl_framebuffer.h"
#include "flutter/shell/platform/linux/fl_opengl_manager.h"

// The Debian 11 sysroot ships Wayland 1.18. Only generated extension
// bindings use the 1.20 marshal API. Keep the dependency optional on old
// sysroots without weakening link checks for any other symbols.
#ifndef WL_MARSHAL_FLAG_DESTROY
#define WL_MARSHAL_FLAG_DESTROY (1 << 0)
#define FL_CHECK_WAYLAND_MARSHAL 1
extern "C" __attribute__((weak, visibility("default"))) struct wl_proxy*
wl_proxy_marshal_flags(struct wl_proxy*,
                       uint32_t,
                       const struct wl_interface*,
                       uint32_t,
                       uint32_t,
                       ...);
#endif

#include "flutter/shell/platform/linux/wayland_vendor/color-management-v1-client-protocol.h"
#include "flutter/shell/platform/linux/wayland_vendor/linux-dmabuf-v1-client-protocol.h"
#include "flutter/shell/platform/linux/wayland_vendor/viewporter-client-protocol.h"

// DRM fourccs (avoid a libdrm include; these are the stable fourcc codes).
#define FL_FOURCC(a, b, c, d)                                     \
  ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | \
   ((uint32_t)(d) << 24))
// [16:16:16:16] R:G:B:A little-endian, IEEE half-float per channel.
#define FL_DRM_FORMAT_ABGR16161616F FL_FOURCC('A', 'B', '4', 'H')

// EGL device-query tokens (define defensively; the bullseye sysroot's eglext.h
// predates EGL_EXT_device_drm_render_node).
#ifndef EGL_DRM_RENDER_NODE_FILE_EXT
#define EGL_DRM_RENDER_NODE_FILE_EXT 0x3377
#endif
#ifndef EGL_DRM_DEVICE_FILE_EXT
#define EGL_DRM_DEVICE_FILE_EXT 0x3233
#endif
#ifndef EGL_DEVICE_EXT
#define EGL_DEVICE_EXT 0x322C
#endif

// One buffer on screen, one queued, one available for the next frame.
static constexpr int kRingSize = 3;

// A single dma-buf slot: a GBM bo rendered into via an EGLImage-backed FBO, and
// presented as the same bo's wl_buffer. Heap-allocated so it survives a resize
// reallocation (moved to the `retired` list, freed on release) without
// invalidating its wl_buffer.release listener data.
typedef struct _HdrBuffer {
  struct _FlCompositorHDR* owner;
  struct gbm_bo* bo;
  // The display the EGLImage was created on. EGL images are display (not
  // context) resources, so teardown works without a current GL context —
  // dispose may run after the raster context is gone.
  EGLDisplay dpy;
  EGLImageKHR image;
  GLuint texture;
  GLuint fbo;
  struct zwp_linux_buffer_params_v1* params;  // Pending asynchronous import.
  struct wl_buffer* buffer;
  gboolean busy;  // Protected by dispatch_mutex until wl_buffer.release.
} HdrBuffer;

// One wl_output we bound (with its color-management extension object). The
// compositor references one of these in wl_surface.enter, and each one emits
// image_description_changed when its color state (HDR on/off, SDR-brightness
// slider, profile) changes.
typedef struct _HdrOutput {
  struct _FlCompositorHDR* owner;
  uint32_t global_name;  // wl_registry name, for global_remove matching
  uint64_t enter_order;  // Zero when the surface is outside this output.
  struct wl_output* output;
  struct wp_color_management_output_v1* cm_output;
} HdrOutput;

struct _FlCompositorHDR {
  GObject parent_instance;

  FlEngine* engine;
  FlOpenGLManager* opengl_manager;

  // Wayland — created on the main thread at construction.
  struct wl_display* display;
  struct wl_event_queue* queue;
  struct wl_registry* registry;  // kept alive for output hotplug
  struct zwp_linux_dmabuf_v1* dmabuf;
  struct wp_viewporter* viewporter;
  struct wl_surface* surface;  // Borrowed from the renderer's FlSubsurface.
  struct wp_viewport* viewport;
  gboolean linear_f16;
  gboolean retry_on_release;
  gboolean disposed;

  // Color management (wp_color_manager_v1). All CM state below is owned by
  // the thread draining the private queue under dispatch_mutex.
  struct wp_color_manager_v1* cm;
  struct wp_color_management_surface_v1* cm_surface;
  GPtrArray* outputs;         // HdrOutput*
  HdrOutput* current_output;  // output the surface is on (default: first)
  uint64_t enter_count;

  // Advertised manager capabilities we require.
  gboolean cap_parametric;
  gboolean cap_set_luminances;
  gboolean cap_ext_linear;
  gboolean cap_srgb_primaries;
  gboolean cap_perceptual;

  // Live luminances of the current output's image description.
  // KWin anchors extended-linear electrical 1.0 at max_lum (clamping above),
  // NOT at reference_lum — so Skia's linear 1.0 = SDR-white frames must be
  // scaled by reference/max at present time to land SDR white on the desktop
  // white and give highlights the (max/reference) headroom above it.
  uint32_t out_min_lum;  // units of 0.0001 cd/m2 (protocol encoding)
  uint32_t out_max_lum;  // cd/m2
  uint32_t out_ref_lum;  // cd/m2
  // The active image description and its scale are latched together when
  // preparing a frame under dispatch_mutex.
  float present_scale;
  gboolean description_dirty;

  // max/reference in thousandths, read cross-thread (plugins poll it via
  // fl_view_get_display_headroom to drive HDR tone mapping) — hence atomic.
  gint headroom_milli;

  // Coalesce headroom notifications while an idle source is pending.
  gboolean headroom_notify_pending;

  // Serializes dispatch of the private queue between the raster thread
  // (present) and the main-loop source, so the Wayland listeners never run
  // concurrently with themselves.
  GMutex dispatch_mutex;
  // Main-loop source that dispatches the private queue while no frames
  // present (see HdrQueueSource). 0 once removed.
  guint queue_source_id;

  // In-flight read of the current output's image description (a get_
  // image_description → ready → get_information → …events… → done chain,
  // advanced by queue dispatch — blocking at setup, per-frame drains after).
  struct wp_image_description_v1* pending_desc;
  struct wp_image_description_info_v1* pending_info;
  uint32_t pending_output_name;
  uint32_t pend_min_lum, pend_max_lum, pend_ref_lum;
  gboolean pend_lum_got;
  gboolean reread_needed;  // change arrived while a read was in flight

  // The surface's own image description (extended-linear at the output's
  // luminances). Recreated whenever the output luminances change;
  // `surface_desc_pending` is awaiting its ready event.
  struct wp_image_description_v1* surface_desc;
  struct wp_image_description_v1* surface_desc_pending;

  // Warn once per allocation failure episode.
  gboolean alloc_warned;
  guint allocation_retries;
  gint64 retry_after;
  gboolean sdr_fallback;

  // Present-shader objects associated with the raster EGL context.
  GLuint program;
  GLint scale_location;
  GLint encode_srgb_location;
  GLint dst_offset_location;
  GLint dst_scale_location;
  GLuint vertex_buffer;
  GLuint vertex_array;

  struct gbm_device* gbm;
  int drm_fd;

  // The raster thread owns the ring and frees retired buffers after release.
  // The private queue may also deliver releases on GTK's main thread.
  HdrBuffer* ring[kRingSize];
  GList* retired;
  size_t ring_w, ring_h;
  GMutex mutex;
};

G_DEFINE_TYPE(FlCompositorHDR, fl_compositor_hdr, G_TYPE_OBJECT)

enum { SIGNAL_HEADROOM_CHANGED, LAST_SIGNAL };

static guint fl_compositor_hdr_signals[LAST_SIGNAL];

static void hdr_schedule_headroom_notify(FlCompositorHDR* self);

static gboolean schedule_frame_idle(gpointer data) {
  fl_engine_schedule_frame(FL_ENGINE(data));
  return G_SOURCE_REMOVE;
}

// A release or description event may be delivered on the raster thread.
// ScheduleFrame has to run on the platform thread.
static void schedule_frame(FlCompositorHDR* self) {
  g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, schedule_frame_idle,
                  g_object_ref(self->engine), g_object_unref);
}

static void hdr_start_output_read(FlCompositorHDR* self);
static void hdr_retag_surface(FlCompositorHDR* self);
static void hdr_output_add(FlCompositorHDR* self,
                           uint32_t name,
                           struct wl_output* output);
static void hdr_output_free(gpointer data);

static void select_remaining_output(FlCompositorHDR* self) {
  HdrOutput* best = nullptr;
  for (guint i = 0; i < self->outputs->len; ++i) {
    auto* output = static_cast<HdrOutput*>(g_ptr_array_index(self->outputs, i));
    if (!best || output->enter_order > best->enter_order) {
      best = output;
    }
  }
  // If the window has left all monitors, retain the last valid profile until
  // the next enter. Unplugging that output requires choosing another one.
  if (!self->current_output || (best && best->enter_order != 0)) {
    self->current_output = best;
    hdr_start_output_read(self);
  }
}

// ---------------------------------------------------------------------------
// registry
// ---------------------------------------------------------------------------
static void registry_global(void* data,
                            struct wl_registry* reg,
                            uint32_t name,
                            const char* iface,
                            uint32_t version) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  if (strcmp(iface, "zwp_linux_dmabuf_v1") == 0 && version >= 3) {
    // Modifier events arrived in v3. Require explicit F16 linear support.
    uint32_t v = 3;
    self->dmabuf = static_cast<struct zwp_linux_dmabuf_v1*>(
        wl_registry_bind(reg, name, &zwp_linux_dmabuf_v1_interface, v));
  } else if (strcmp(iface, "wp_viewporter") == 0) {
    self->viewporter = static_cast<struct wp_viewporter*>(
        wl_registry_bind(reg, name, &wp_viewporter_interface, 1));
  } else if (strcmp(iface, "wp_color_manager_v1") == 0) {
    self->cm = static_cast<struct wp_color_manager_v1*>(
        wl_registry_bind(reg, name, &wp_color_manager_v1_interface, 1));
  } else if (strcmp(iface, "wl_output") == 0) {
    uint32_t v = version < 2 ? version : 2;
    struct wl_output* output = static_cast<struct wl_output*>(
        wl_registry_bind(reg, name, &wl_output_interface, v));
    hdr_output_add(self, name, output);
  }
}

// Output unplugged (dock/monitor hotplug). Dispatched on whichever thread
// drains the queue (raster, post-setup).
static void registry_global_remove(void* data,
                                   struct wl_registry* reg,
                                   uint32_t name) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  if (self->outputs == nullptr) {
    return;
  }
  for (guint i = 0; i < self->outputs->len; i++) {
    HdrOutput* o = static_cast<HdrOutput*>(g_ptr_array_index(self->outputs, i));
    if (o->global_name != name) {
      continue;
    }
    gboolean was_current = (self->current_output == o);
    g_ptr_array_remove_index(self->outputs, i);  // frees via hdr_output_free
    if (was_current) {
      self->current_output = nullptr;
      select_remaining_output(self);
    }
    return;
  }
}
static const struct wl_registry_listener registry_listener = {
    registry_global, registry_global_remove};

static void dmabuf_format(void* d, struct zwp_linux_dmabuf_v1* o, uint32_t f) {}
static void dmabuf_modifier(void* d,
                            struct zwp_linux_dmabuf_v1* o,
                            uint32_t f,
                            uint32_t hi,
                            uint32_t lo) {
  if (f == FL_DRM_FORMAT_ABGR16161616F && hi == 0 && lo == 0) {
    FL_COMPOSITOR_HDR(d)->linear_f16 = TRUE;
  }
}
static const struct zwp_linux_dmabuf_v1_listener dmabuf_listener = {
    dmabuf_format, dmabuf_modifier};

// ---------------------------------------------------------------------------
// wp_color_manager_v1 capability events
// ---------------------------------------------------------------------------
static void cm_supported_intent(void* data,
                                struct wp_color_manager_v1* cm,
                                uint32_t render_intent) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  if (render_intent == WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL) {
    self->cap_perceptual = TRUE;
  }
}
static void cm_supported_feature(void* data,
                                 struct wp_color_manager_v1* cm,
                                 uint32_t feature) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  if (feature == WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC) {
    self->cap_parametric = TRUE;
  }
  if (feature == WP_COLOR_MANAGER_V1_FEATURE_SET_LUMINANCES) {
    self->cap_set_luminances = TRUE;
  }
}
static void cm_supported_tf_named(void* data,
                                  struct wp_color_manager_v1* cm,
                                  uint32_t tf) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  if (tf == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR) {
    self->cap_ext_linear = TRUE;
  }
}
static void cm_supported_primaries_named(void* data,
                                         struct wp_color_manager_v1* cm,
                                         uint32_t primaries) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  if (primaries == WP_COLOR_MANAGER_V1_PRIMARIES_SRGB) {
    self->cap_srgb_primaries = TRUE;
  }
}
static void cm_done(void* data, struct wp_color_manager_v1* cm) {}
static const struct wp_color_manager_v1_listener cm_listener = {
    cm_supported_intent, cm_supported_feature, cm_supported_tf_named,
    cm_supported_primaries_named, cm_done};

// ---------------------------------------------------------------------------
// image-description events. One listener serves both in-flight objects; the
// object pointer routes: `pending_desc` is an output description being read,
// `surface_desc_pending` is our own extended-linear description awaiting
// ready before it can be set on the surface.
// ---------------------------------------------------------------------------
static void info_done(void* data, struct wp_image_description_info_v1* info);
static void info_icc_file(void* data,
                          struct wp_image_description_info_v1* info,
                          int32_t fd,
                          uint32_t size) {
  if (fd >= 0) {
    close(fd);
  }
}
static void info_primaries(void* data,
                           struct wp_image_description_info_v1* info,
                           int32_t rx,
                           int32_t ry,
                           int32_t gx,
                           int32_t gy,
                           int32_t bx,
                           int32_t by,
                           int32_t wx,
                           int32_t wy) {}
static void info_primaries_named(void* data,
                                 struct wp_image_description_info_v1* info,
                                 uint32_t primaries) {}
static void info_tf_power(void* data,
                          struct wp_image_description_info_v1* info,
                          uint32_t eexp) {}
static void info_tf_named(void* data,
                          struct wp_image_description_info_v1* info,
                          uint32_t tf) {}
static void info_luminances(void* data,
                            struct wp_image_description_info_v1* info,
                            uint32_t min_lum,
                            uint32_t max_lum,
                            uint32_t reference_lum) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  self->pend_min_lum = min_lum;
  self->pend_max_lum = max_lum;
  self->pend_ref_lum = reference_lum;
  self->pend_lum_got = TRUE;
}
static void info_target_primaries(void* data,
                                  struct wp_image_description_info_v1* info,
                                  int32_t rx,
                                  int32_t ry,
                                  int32_t gx,
                                  int32_t gy,
                                  int32_t bx,
                                  int32_t by,
                                  int32_t wx,
                                  int32_t wy) {}
static void info_target_luminance(void* data,
                                  struct wp_image_description_info_v1* info,
                                  uint32_t min_lum,
                                  uint32_t max_lum) {}
static void info_target_max_cll(void* data,
                                struct wp_image_description_info_v1* info,
                                uint32_t max_cll) {}
static void info_target_max_fall(void* data,
                                 struct wp_image_description_info_v1* info,
                                 uint32_t max_fall) {}
static const struct wp_image_description_info_v1_listener info_listener = {
    info_done,
    info_icc_file,
    info_primaries,
    info_primaries_named,
    info_tf_power,
    info_tf_named,
    info_luminances,
    info_target_primaries,
    info_target_luminance,
    info_target_max_cll,
    info_target_max_fall};

static void desc_failed(void* data,
                        struct wp_image_description_v1* desc,
                        uint32_t cause,
                        const char* msg) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  g_warning("FlCompositorHDR: image description failed (cause=%u): %s", cause,
            msg != nullptr ? msg : "");
  if (desc == self->pending_desc) {
    wp_image_description_v1_destroy(self->pending_desc);
    self->pending_desc = nullptr;
    if (self->reread_needed) {
      self->reread_needed = FALSE;
      hdr_start_output_read(self);
    }
  } else if (desc == self->surface_desc_pending) {
    wp_image_description_v1_destroy(self->surface_desc_pending);
    self->surface_desc_pending = nullptr;
  }
}
static void desc_ready(void* data,
                       struct wp_image_description_v1* desc,
                       uint32_t identity) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  if (desc == self->pending_desc) {
    // Output description ready: ask for its parameters.
    self->pend_min_lum = self->pend_max_lum = self->pend_ref_lum = 0;
    self->pend_lum_got = FALSE;
    self->pending_info = wp_image_description_v1_get_information(desc);
    wp_image_description_info_v1_add_listener(self->pending_info,
                                              &info_listener, self);
  } else if (desc == self->surface_desc_pending) {
    // Do not retag the surface in this callback. The raster thread might
    // already be drawing with the previous scale. Latch both at frame start.
    const bool initial = self->surface_desc == nullptr;
    g_clear_pointer(&self->surface_desc, wp_image_description_v1_destroy);
    self->surface_desc = desc;
    self->surface_desc_pending = nullptr;
    self->description_dirty = TRUE;
    self->present_scale = static_cast<float>(self->out_ref_lum) /
                          static_cast<float>(self->out_max_lum);
    const gint headroom_milli =
        static_cast<gint>(CLAMP(1000.0 * self->out_max_lum / self->out_ref_lum,
                                1000.0, static_cast<double>(G_MAXINT)));
    const bool changed =
        headroom_milli != g_atomic_int_get(&self->headroom_milli);
    g_atomic_int_set(&self->headroom_milli, headroom_milli);
    if (!initial) {
      if (changed) {
        hdr_schedule_headroom_notify(self);
      }
      schedule_frame(self);
    }
  }
}
static void desc_ready2(void* data,
                        struct wp_image_description_v1* desc,
                        uint32_t identity_hi,
                        uint32_t identity_lo) {
  desc_ready(data, desc, identity_lo);
}
static const struct wp_image_description_v1_listener desc_listener = {
    desc_failed, desc_ready, desc_ready2};

// Main-thread half of the headroom-change notification: emit the signal so
// FlView (and through it, application code) can react — e.g. re-render HDR
// content tone-mapped to the new headroom. Consumers read the new value via
// fl_compositor_hdr_get_headroom_milli.
static gboolean headroom_notify_idle(gpointer data) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  g_mutex_lock(&self->mutex);
  self->headroom_notify_pending = FALSE;
  gboolean disposed = self->disposed;
  g_mutex_unlock(&self->mutex);
  if (!disposed) {
    g_signal_emit(self, fl_compositor_hdr_signals[SIGNAL_HEADROOM_CHANGED], 0);
  }
  g_object_unref(self);
  return G_SOURCE_REMOVE;
}

// Raster-thread half: the output-description read runs on the private queue
// dispatched during present, so hop to the main thread (holding a ref) to
// emit. Coalesces — at most one emission is in flight at a time.
static void hdr_schedule_headroom_notify(FlCompositorHDR* self) {
  g_mutex_lock(&self->mutex);
  gboolean skip = self->headroom_notify_pending || self->disposed;
  if (!skip) {
    self->headroom_notify_pending = TRUE;
  }
  g_mutex_unlock(&self->mutex);
  if (!skip) {
    g_idle_add(headroom_notify_idle, g_object_ref(self));
  }
}

// End of an output-description read: adopt the values, rescale, retag.
static void info_done(void* data, struct wp_image_description_info_v1* info) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  if (info != self->pending_info) {
    return;
  }
  wp_image_description_info_v1_destroy(self->pending_info);
  self->pending_info = nullptr;
  if (self->pending_desc != nullptr) {
    wp_image_description_v1_destroy(self->pending_desc);
    self->pending_desc = nullptr;
  }

  // A window can leave the queried output before its response arrives.
  if (!self->current_output ||
      self->current_output->global_name != self->pending_output_name) {
    self->reread_needed = FALSE;
    hdr_start_output_read(self);
    return;
  }
  if (self->pend_lum_got && self->pend_max_lum > 0 && self->pend_ref_lum > 0) {
    gboolean changed = self->pend_min_lum != self->out_min_lum ||
                       self->pend_max_lum != self->out_max_lum ||
                       self->pend_ref_lum != self->out_ref_lum;
    self->out_min_lum = self->pend_min_lum;
    self->out_max_lum = self->pend_max_lum;
    self->out_ref_lum = self->pend_ref_lum;
    if (changed) {
      g_debug(
          "FlCompositorHDR: output luminances min=%.4f max=%u ref=%u cd/m2 "
          "(headroom %.2fx)",
          self->out_min_lum / 1e4, self->out_max_lum, self->out_ref_lum,
          (double)self->out_max_lum / self->out_ref_lum);
      hdr_retag_surface(self);
    }
  } else {
    g_warning(
        "FlCompositorHDR: output image description carried no luminances; "
        "keeping previous values");
  }

  if (self->reread_needed) {
    self->reread_needed = FALSE;
    hdr_start_output_read(self);
  }
}

// ---------------------------------------------------------------------------
// output color state
// ---------------------------------------------------------------------------
static void cm_output_changed(void* data,
                              struct wp_color_management_output_v1* cm_output) {
  HdrOutput* o = static_cast<HdrOutput*>(data);
  FlCompositorHDR* self = o->owner;
  // Only the output the surface is on drives the scale/tag. (KWin re-emits
  // this when HDR is toggled or the SDR-brightness slider moves.)
  if (self->current_output == o) {
    hdr_start_output_read(self);
  }
}
static const struct wp_color_management_output_v1_listener cm_output_listener =
    {cm_output_changed};

static void hdr_output_free(gpointer data) {
  HdrOutput* o = static_cast<HdrOutput*>(data);
  if (o->cm_output != nullptr) {
    wp_color_management_output_v1_destroy(o->cm_output);
  }
  if (o->output != nullptr) {
    wl_output_destroy(o->output);
  }
  g_free(o);
}

static void hdr_output_add(FlCompositorHDR* self,
                           uint32_t name,
                           struct wl_output* output) {
  HdrOutput* o = g_new0(HdrOutput, 1);
  o->owner = self;
  o->global_name = name;
  o->output = output;
  // During the initial registry roundtrip `cm` may not be bound yet (global
  // order is arbitrary); hdr_setup fills cm_output in afterwards. For hotplug
  // (post-setup) cm is available immediately.
  if (self->cm != nullptr) {
    o->cm_output = wp_color_manager_v1_get_output(self->cm, output);
    wp_color_management_output_v1_add_listener(o->cm_output,
                                               &cm_output_listener, o);
  }
  g_ptr_array_add(self->outputs, o);
  if (self->current_output == nullptr) {
    self->current_output = o;
    if (self->surface_desc) {
      hdr_start_output_read(self);  // First output after unplugging them all.
    }
  }
}

// Begin (or queue) a read of the current output's image description.
static void hdr_start_output_read(FlCompositorHDR* self) {
  if (self->sdr_fallback || self->current_output == nullptr ||
      self->current_output->cm_output == nullptr) {
    return;
  }
  if (self->pending_desc != nullptr || self->pending_info != nullptr) {
    self->reread_needed = TRUE;
    return;
  }
  self->pending_output_name = self->current_output->global_name;
  self->pending_desc = wp_color_management_output_v1_get_image_description(
      self->current_output->cm_output);
  wp_image_description_v1_add_listener(self->pending_desc, &desc_listener,
                                       self);
}

// (Re)create the surface's extended-linear image description at the current
// output luminances. Applied asynchronously when its ready event arrives.
static void hdr_retag_surface(FlCompositorHDR* self) {
  if ((self->cm_surface == nullptr && self->surface_desc == nullptr) ||
      self->out_max_lum == 0 || self->out_ref_lum == 0) {
    return;
  }
  if (self->surface_desc_pending != nullptr) {
    // A retag is already in flight; the newest luminances will win because
    // info_done calls us again only on change — drop the stale attempt.
    wp_image_description_v1_destroy(self->surface_desc_pending);
    self->surface_desc_pending = nullptr;
  }
  struct wp_image_description_creator_params_v1* creator =
      wp_color_manager_v1_create_parametric_creator(self->cm);
  wp_image_description_creator_params_v1_set_tf_named(
      creator, WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR);
  wp_image_description_creator_params_v1_set_primaries_named(
      creator, WP_COLOR_MANAGER_V1_PRIMARIES_SRGB);
  // min_lum is in 0.0001 cd/m2 units; max/reference in cd/m2. Declare the
  // output's own volume: we pre-scale pixels by reference/max, so our content
  // exactly fills [0, max] with SDR white at reference.
  wp_image_description_creator_params_v1_set_luminances(
      creator, self->out_min_lum, self->out_max_lum, self->out_ref_lum);
  self->surface_desc_pending =
      wp_image_description_creator_params_v1_create(creator);
  wp_image_description_v1_add_listener(self->surface_desc_pending,
                                       &desc_listener, self);
}

// ---------------------------------------------------------------------------
// wl_surface enter/leave — which output is the window on? The compositor
// sends enter per bound wl_output object; only references to OUR bindings
// match (GDK's bindings for the same globals are ignored).
// ---------------------------------------------------------------------------
static void surface_enter(void* data,
                          struct wl_surface* surface,
                          struct wl_output* output) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(data);
  for (guint i = 0; i < self->outputs->len; i++) {
    HdrOutput* o = static_cast<HdrOutput*>(g_ptr_array_index(self->outputs, i));
    if (o->output == output) {
      o->enter_order = ++self->enter_count;
      if (self->current_output != o) {
        self->current_output = o;
        hdr_start_output_read(self);
      }
      return;
    }
  }
}
static void surface_leave(void* data,
                          struct wl_surface* surface,
                          struct wl_output* output) {
  auto* self = FL_COMPOSITOR_HDR(data);
  for (guint i = 0; i < self->outputs->len; ++i) {
    auto* o = static_cast<HdrOutput*>(g_ptr_array_index(self->outputs, i));
    if (o->output == output) {
      o->enter_order = 0;
      if (self->current_output == o) {
        select_remaining_output(self);
      }
      return;
    }
  }
}
static const struct wl_surface_listener surface_listener = {surface_enter,
                                                            surface_leave};

// ---------------------------------------------------------------------------
// buffer lifecycle
// ---------------------------------------------------------------------------
// `have_gl` = a GL context is current. GL names (FBO/texture) can only be
// deleted with a context; when none exists (dispose after context teardown)
// they die with the context, and everything else — the EGL image (a display
// resource), the wl_buffer, the gbm_bo — is still freed.
static void hdr_buffer_free(HdrBuffer* b, gboolean have_gl) {
  if (!b) {
    return;
  }
  if (have_gl) {
    if (b->fbo) {
      glDeleteFramebuffers(1, &b->fbo);
    }
    if (b->texture) {
      glDeleteTextures(1, &b->texture);
    }
  }
  if (b->image != EGL_NO_IMAGE_KHR) {
    // Don't call eglDestroyImageKHR through epoxy: epoxy resolves EGL
    // extension symbols against the current display, and the window-close
    // dispose path has none, so its dispatch would abort(). A raw
    // eglGetProcAddress pointer (core EGL, resolvable with no display)
    // only needs b->dpy to be valid.
    PFNEGLDESTROYIMAGEKHRPROC destroy_image =
        reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(
            eglGetProcAddress("eglDestroyImageKHR"));
    if (destroy_image != nullptr) {
      destroy_image(b->dpy, b->image);
    }
  }
  g_clear_pointer(&b->params, zwp_linux_buffer_params_v1_destroy);
  if (b->buffer) {
    wl_buffer_destroy(b->buffer);
  }
  if (b->bo) {
    gbm_bo_destroy(b->bo);
  }
  g_free(b);
}

// Releases can arrive on either thread. Retired slots are freed later on
// the raster thread where the owning GL context is current.
static void buffer_release(void* data, struct wl_buffer* buffer) {
  HdrBuffer* b = static_cast<HdrBuffer*>(data);
  FlCompositorHDR* self = b->owner;
  b->busy = FALSE;
  gboolean retry = self->retry_on_release;
  self->retry_on_release = FALSE;
  if (retry) {
    // Never block a full ring, but don't lose the final frame of an animation.
    schedule_frame(self);
  }
}
static const struct wl_buffer_listener buffer_listener = {buffer_release};

// Import can fail even for an advertised format. The asynchronous protocol
// reports a recoverable failure instead of disconnecting the entire client.
// Callbacks and slot destruction are serialized by dispatch_mutex.
static void buffer_created(void* data,
                           struct zwp_linux_buffer_params_v1* params,
                           struct wl_buffer* buffer) {
  auto* b = static_cast<HdrBuffer*>(data);
  zwp_linux_buffer_params_v1_destroy(params);
  b->params = nullptr;
  b->buffer = buffer;
  if (buffer) {
    wl_buffer_add_listener(buffer, &buffer_listener, b);
  }
  if (b->owner->queue_source_id != 0) {
    schedule_frame(b->owner);
  }
}

static void buffer_failed(void* data,
                          struct zwp_linux_buffer_params_v1* params) {
  buffer_created(data, params, nullptr);
}

static const struct zwp_linux_buffer_params_v1_listener params_listener = {
    buffer_created, buffer_failed};

// Free retired buffers the compositor has released. Raster-thread-only (GL
// deletes need the raster context); called from present_layers.
static void hdr_sweep_retired(FlCompositorHDR* self) {
  for (GList* l = self->retired; l != nullptr;) {
    GList* next = l->next;
    HdrBuffer* b = static_cast<HdrBuffer*>(l->data);
    if (!b->busy) {
      self->retired = g_list_delete_link(self->retired, l);
      hdr_buffer_free(b, TRUE);
    }
    l = next;
  }
}

static HdrBuffer* hdr_buffer_new(FlCompositorHDR* self, size_t w, size_t h) {
  HdrBuffer* b = g_new0(HdrBuffer, 1);
  b->owner = self;
  b->image = EGL_NO_IMAGE_KHR;

  b->bo = gbm_bo_create(self->gbm, w, h, FL_DRM_FORMAT_ABGR16161616F,
                        GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING);
  if (!b->bo) {
    if (!self->alloc_warned) {
      self->alloc_warned = TRUE;
      g_warning("FlCompositorHDR: gbm_bo_create %zux%zu (F16) failed", w, h);
    }
    hdr_buffer_free(b, TRUE);
    return nullptr;
  }
  uint32_t stride = gbm_bo_get_stride(b->bo);
  uint32_t offset = gbm_bo_get_offset(b->bo, 0);

  EGLDisplay dpy = eglGetCurrentDisplay();
  b->dpy = dpy;
  int fd_egl = gbm_bo_get_fd(b->bo);
  if (fd_egl < 0) {
    hdr_buffer_free(b, TRUE);
    return nullptr;
  }
  EGLint attrs[] = {EGL_WIDTH,
                    (EGLint)w,
                    EGL_HEIGHT,
                    (EGLint)h,
                    EGL_LINUX_DRM_FOURCC_EXT,
                    (EGLint)FL_DRM_FORMAT_ABGR16161616F,
                    EGL_DMA_BUF_PLANE0_FD_EXT,
                    fd_egl,
                    EGL_DMA_BUF_PLANE0_OFFSET_EXT,
                    (EGLint)offset,
                    EGL_DMA_BUF_PLANE0_PITCH_EXT,
                    (EGLint)stride,
                    EGL_NONE};
  b->image = eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT,
                               (EGLClientBuffer)NULL, attrs);
  close(fd_egl);
  if (b->image == EGL_NO_IMAGE_KHR) {
    if (!self->alloc_warned) {
      self->alloc_warned = TRUE;
      g_warning("FlCompositorHDR: eglCreateImageKHR (F16) failed egl=0x%x",
                eglGetError());
    }
    hdr_buffer_free(b, TRUE);
    return nullptr;
  }

  GLint saved_texture, saved_read, saved_draw;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &saved_texture);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &saved_read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &saved_draw);
  glGenTextures(1, &b->texture);
  glBindTexture(GL_TEXTURE_2D, b->texture);
  glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, (GLeglImageOES)b->image);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

  glGenFramebuffers(1, &b->fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, b->fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                         b->texture, 0);
  gboolean complete =
      glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  glBindTexture(GL_TEXTURE_2D, saved_texture);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, saved_read);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, saved_draw);
  if (!complete) {
    if (!self->alloc_warned) {
      self->alloc_warned = TRUE;
      g_warning("FlCompositorHDR: F16 dma-buf FBO incomplete");
    }
    hdr_buffer_free(b, TRUE);
    return nullptr;
  }

  int fd_wl = gbm_bo_get_fd(b->bo);
  if (fd_wl < 0) {
    hdr_buffer_free(b, TRUE);
    return nullptr;
  }
  b->params = zwp_linux_dmabuf_v1_create_params(self->dmabuf);
  if (!b->params) {
    close(fd_wl);
    hdr_buffer_free(b, TRUE);
    return nullptr;
  }
  zwp_linux_buffer_params_v1_add_listener(b->params, &params_listener, b);
  zwp_linux_buffer_params_v1_add(b->params, fd_wl, 0, offset, stride, 0, 0);
  close(fd_wl);
  zwp_linux_buffer_params_v1_create(b->params, w, h,
                                    FL_DRM_FORMAT_ABGR16161616F, 0);
  wl_display_flush(self->display);
  return b;
}

// ---------------------------------------------------------------------------
// GBM device on the GL context's own render node (raster thread) — no
// cross-GPU write; KWin imports the result for the display (standard PRIME).
// ---------------------------------------------------------------------------
// Try to adopt `node` as the GBM allocation device: open it, create the GBM
// device, and VALIDATE it by allocating (and freeing) a minimal buffer of the
// ring's actual format — a device whose GBM backend cannot allocate our
// buffers (e.g. the NVIDIA proprietary driver's allocator, which rejects
// LINEAR render buffers of these formats) is rejected here instead of
// failing on every frame later. On success the fd/device are stored on
// `self`; on failure everything is cleaned up and FALSE is returned.
static gboolean hdr_gbm_try_node(FlCompositorHDR* self, const char* node) {
  int fd = open(node, O_RDWR | O_CLOEXEC);
  if (fd < 0) {
    return FALSE;
  }
  struct gbm_device* gbm = gbm_create_device(fd);
  if (gbm == nullptr) {
    close(fd);
    return FALSE;
  }
  struct gbm_bo* probe =
      gbm_bo_create(gbm, 16, 16, FL_DRM_FORMAT_ABGR16161616F,
                    GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING);
  if (probe == nullptr) {
    gbm_device_destroy(gbm);
    close(fd);
    return FALSE;
  }
  gbm_bo_destroy(probe);
  self->drm_fd = fd;
  self->gbm = gbm;
  g_debug("FlCompositorHDR: GBM allocation device = %s (backend %s)", node,
          gbm_device_get_backend_name(self->gbm));
  return TRUE;
}

static gboolean hdr_gbm_ensure(FlCompositorHDR* self) {
  if (self->gbm) {
    return TRUE;
  }
  // First choice: the node of the GL context's own device (same-GPU
  // allocation, no cross-device import).
  EGLDisplay dpy = eglGetCurrentDisplay();
  if (dpy != EGL_NO_DISPLAY &&
      epoxy_has_egl_extension(dpy, "EGL_EXT_device_query")) {
    EGLAttrib dev = 0;
    if (eglQueryDisplayAttribEXT(dpy, EGL_DEVICE_EXT, &dev) && dev) {
      const char* node = eglQueryDeviceStringEXT((EGLDeviceEXT)dev,
                                                 EGL_DRM_RENDER_NODE_FILE_EXT);
      if (node == nullptr) {
        node =
            eglQueryDeviceStringEXT((EGLDeviceEXT)dev, EGL_DRM_DEVICE_FILE_EXT);
      }
      if (node != nullptr && hdr_gbm_try_node(self, node)) {
        return TRUE;
      }
    }
  }
  // Fallback: scan the render nodes and adopt the first whose GBM backend
  // passes the allocation probe. DRM node numbers are assigned in device
  // enumeration order, which is NOT stable across boots (a hybrid box can
  // swap renderD128/renderD129 on reboot), so a fixed node name is never
  // correct here. LINEAR buffers import across devices, so a non-GL-device
  // allocator still composites correctly. Render nodes occupy DRM minors
  // 128-191; probing an absent node fails fast in open().
  for (int i = 128; i < 192; i++) {
    g_autofree gchar* node = g_strdup_printf("/dev/dri/renderD%d", i);
    if (hdr_gbm_try_node(self, node)) {
      return TRUE;
    }
  }
  g_warning(
      "FlCompositorHDR: no render node with a GBM backend that can allocate "
      "the present ring (F16 linear) — falling back");
  return FALSE;
}

// Round a buffer dimension up so an interactive grow-drag reallocates the
// ring a handful of times (once per 256-px band) instead of once per pixel.
static size_t hdr_round_up_dim(size_t dim) {
  return (dim + 255) & ~(size_t)255;
}

static void hdr_release_buffers(FlCompositorHDR* self, gboolean have_gl) {
  for (auto*& b : self->ring) {
    hdr_buffer_free(b, have_gl);
    b = nullptr;
  }
  for (GList* l = self->retired; l; l = l->next) {
    hdr_buffer_free(static_cast<HdrBuffer*>(l->data), have_gl);
  }
  g_clear_pointer(&self->retired, g_list_free);
}

// Keep the engine's linear F16 contract. Dart shaders and cached Skia surfaces
// already rely on it. The ordinary EGL window will receive encoded sRGB.
static void hdr_fallback_to_sdr(FlCompositorHDR* self) {
  g_warning("FlCompositorHDR: persistent buffer failure, using SDR presentation");
  self->sdr_fallback = TRUE;
  // Destroying these objects resets their state on the next surface commit.
  g_clear_pointer(&self->viewport, wp_viewport_destroy);
  g_clear_pointer(&self->cm_surface, wp_color_management_surface_v1_destroy);
  g_clear_pointer(&self->surface_desc_pending, wp_image_description_v1_destroy);
  g_clear_pointer(&self->surface_desc, wp_image_description_v1_destroy);
  g_clear_pointer(&self->pending_info, wp_image_description_info_v1_destroy);
  g_clear_pointer(&self->pending_desc, wp_image_description_v1_destroy);
  hdr_release_buffers(self, TRUE);
  g_atomic_int_set(&self->headroom_milli, 1000);
  hdr_schedule_headroom_notify(self);
}

// Reuse a size class during interactive resize. A window that has shrunk
// substantially should not retain three full-screen F16 buffers indefinitely.
static HdrBuffer* hdr_acquire_buffer(FlCompositorHDR* self,
                                     size_t w,
                                     size_t h) {
  if (self->viewport) {
    const bool fits = w <= self->ring_w && h <= self->ring_h;
    if (fits && w * 2 >= self->ring_w && h * 2 >= self->ring_h) {
      w = self->ring_w;
      h = self->ring_h;
    } else {
      w = hdr_round_up_dim(w);
      h = hdr_round_up_dim(h);
    }
  }

  if (self->ring_w != w || self->ring_h != h) {
    for (HdrBuffer*& b : self->ring) {
      if (b != nullptr) {
        self->retired = g_list_prepend(self->retired, b);
        b = nullptr;
      }
    }
    self->ring_w = w;
    self->ring_h = h;
  }
  hdr_sweep_retired(self);

  // Allocate slots on demand. Prefer any reusable one to a pending import
  // or a new allocation. At 4K each slot costs about 64 MiB.
  HdrBuffer** empty = nullptr;
  bool pending = false;
  bool failed = false;
  self->retry_on_release = FALSE;
  for (auto*& b : self->ring) {
    if (!b) {
      empty = &b;
    } else if (b->params) {
      pending = true;
    } else if (!b->buffer) {
      // Import failed. The private queue only marks the result. GL resources
      // are freed here on the raster thread.
      hdr_buffer_free(b, TRUE);
      b = nullptr;
      empty = &b;
      failed = true;
    } else if (!b->busy) {
      self->allocation_retries = 0;
      self->retry_after = 0;
      self->alloc_warned = FALSE;
      b->busy = TRUE;
      return b;
    }
  }
  if (pending) {
    return nullptr;  // The import listener requests a new frame.
  }
  if (!empty) {
    self->retry_on_release = TRUE;
    return nullptr;
  }
  if (self->retry_after && g_get_monotonic_time() < self->retry_after) {
    return nullptr;
  }
  if (!failed) {
    *empty = hdr_buffer_new(self, w, h);
    if (*empty) {
      return nullptr;  // Wait for created/failed without blocking raster.
    }
  }
  if (self->allocation_retries < 3) {
    const guint delay_ms = 100u << self->allocation_retries++;
    self->retry_after = g_get_monotonic_time() + delay_ms * 1000;
    g_timeout_add_full(G_PRIORITY_DEFAULT, delay_ms, schedule_frame_idle,
                       g_object_ref(self->engine), g_object_unref);
  } else {
    hdr_fallback_to_sdr(self);
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// present shader — a fullscreen textured quad that Y-flips the backing store
// into the slot FBO and applies the whole-surface reference/max scale.
//
// A draw (not glBlitFramebuffer) for two reasons: the scale must be applied
// per-pixel to EVERY composited pixel (UI chrome included — KWin anchors
// extended-linear 1.0 at max_lum for the whole surface, so unscaled white UI
// would display at panel peak), and blits into the 3rd+ concurrent LINEAR
// DMA-BUF render target can silently fail on Intel Iris/Arrow Lake.
// ---------------------------------------------------------------------------
static const char* present_vertex_src =
    "attribute vec2 position;\n"
    "attribute vec2 in_texcoord;\n"
    "uniform vec2 dst_offset;\n"
    "uniform vec2 dst_scale;\n"
    "varying vec2 texcoord;\n"
    "\n"
    "void main() {\n"
    "  vec2 p = dst_offset + position * dst_scale;\n"
    "  gl_Position = vec4(p * 2.0 - 1.0, 0, 1);\n"
    "  texcoord = in_texcoord;\n"
    "}\n";

static const char* present_fragment_src =
    "#ifdef GL_ES\n"
    "precision highp float;\n"
    "precision highp sampler2D;\n"
    "#endif\n"
    "\n"
    "uniform sampler2D texture;\n"
    "uniform float out_scale;\n"
    "uniform bool encode_srgb;\n"
    "varying vec2 texcoord;\n"
    "\n"
    "void main() {\n"
    "  vec4 c = texture2D(texture, texcoord);\n"
    "  if (encode_srgb) {\n"
    "    vec3 rgb = clamp(c.rgb / max(c.a, 0.000001), 0.0, 1.0);\n"
    "    vec3 high = 1.055 * pow(rgb, vec3(1.0 / 2.4)) - 0.055;\n"
    "    rgb = mix(12.92 * rgb, high, step(vec3(0.0031308), rgb));\n"
    "    gl_FragColor = vec4(rgb * c.a, c.a);\n"
    "  } else {\n"
    "    gl_FragColor = vec4(c.rgb * out_scale, c.a);\n"
    "  }\n"
    "}\n";

static gchar* hdr_get_shader_log(GLuint shader) {
  GLint log_length = 0;
  glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_length);
  gchar* log = static_cast<gchar*>(g_malloc0(log_length + 1));
  glGetShaderInfoLog(shader, log_length, nullptr, log);
  return log;
}

// Compile the present program once before handing the context to raster.
static gboolean hdr_program_ensure(FlCompositorHDR* self) {
  if (self->program != 0) {
    return TRUE;
  }

  GLuint vertex_shader = glCreateShader(GL_VERTEX_SHADER);
  glShaderSource(vertex_shader, 1, &present_vertex_src, nullptr);
  glCompileShader(vertex_shader);
  GLint vertex_status = GL_FALSE;
  glGetShaderiv(vertex_shader, GL_COMPILE_STATUS, &vertex_status);

  GLuint fragment_shader = glCreateShader(GL_FRAGMENT_SHADER);
  glShaderSource(fragment_shader, 1, &present_fragment_src, nullptr);
  glCompileShader(fragment_shader);
  GLint fragment_status = GL_FALSE;
  glGetShaderiv(fragment_shader, GL_COMPILE_STATUS, &fragment_status);

  GLuint program = 0;
  GLint link_status = GL_FALSE;
  if (vertex_status == GL_TRUE && fragment_status == GL_TRUE) {
    program = glCreateProgram();
    glAttachShader(program, vertex_shader);
    glAttachShader(program, fragment_shader);
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &link_status);
  }

  if (vertex_status != GL_TRUE) {
    g_autofree gchar* log = hdr_get_shader_log(vertex_shader);
    g_warning("FlCompositorHDR: vertex shader failed: %s", log);
  }
  if (fragment_status != GL_TRUE) {
    g_autofree gchar* log = hdr_get_shader_log(fragment_shader);
    g_warning("FlCompositorHDR: fragment shader failed: %s", log);
  }
  glDeleteShader(vertex_shader);
  glDeleteShader(fragment_shader);
  if (link_status != GL_TRUE) {
    g_warning("FlCompositorHDR: present program failed to link");
    if (program != 0) {
      glDeleteProgram(program);
    }
    return FALSE;
  }

  self->program = program;
  self->scale_location = glGetUniformLocation(program, "out_scale");
  self->encode_srgb_location = glGetUniformLocation(program, "encode_srgb");
  self->dst_offset_location = glGetUniformLocation(program, "dst_offset");
  self->dst_scale_location = glGetUniformLocation(program, "dst_scale");
  GLint texture_location = glGetUniformLocation(program, "texture");

  // Unit quad (pos.xy in [0,1] — the vertex shader maps it through the
  // per-layer dst rect to NDC; layer 0 uses offset 0 / scale 1 =
  // fullscreen). The v coordinate is flipped relative to position so the
  // bottom-left-origin GL backing store lands top-row-first in the dma-buf,
  // which is what the Wayland buffer expects (same flip the previous
  // glBlitFramebuffer(0,0,w,h -> 0,h,w,0) did).
  GLfloat vertex_data[] = {
      0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 1, 0, 1, 1, 1, 1, 1, 0,
  };
  GLint saved_array_buffer = 0;
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &saved_array_buffer);
  glGenBuffers(1, &self->vertex_buffer);
  glBindBuffer(GL_ARRAY_BUFFER, self->vertex_buffer);
  glBufferData(GL_ARRAY_BUFFER, sizeof(vertex_data), vertex_data,
               GL_STATIC_DRAW);
  // Cache the VAO and attributes for the lifetime of the raster context.
  GLint saved_vao = 0;
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &saved_vao);
  glGenVertexArrays(1, &self->vertex_array);
  glBindVertexArray(self->vertex_array);
  GLint position = glGetAttribLocation(program, "position");
  GLint texcoord = glGetAttribLocation(program, "in_texcoord");
  glEnableVertexAttribArray(position);
  glVertexAttribPointer(position, 2, GL_FLOAT, GL_FALSE, sizeof(GLfloat) * 4,
                        nullptr);
  glEnableVertexAttribArray(texcoord);
  glVertexAttribPointer(texcoord, 2, GL_FLOAT, GL_FALSE, sizeof(GLfloat) * 4,
                        reinterpret_cast<void*>(sizeof(GLfloat) * 2));
  glBindVertexArray(saved_vao);
  glBindBuffer(GL_ARRAY_BUFFER, saved_array_buffer);

  GLint saved_program = 0;
  glGetIntegerv(GL_CURRENT_PROGRAM, &saved_program);
  glUseProgram(program);
  glUniform1i(texture_location, 0);  // sampler on texture unit 0
  glUseProgram(saved_program);
  return TRUE;
}

// Draw the backing store into the slot FBO. present_layers runs in Skia's
// raster GL context, so EVERY piece of state the draw touches is saved and
// restored — Skia must see its context untouched. (The old blit only needed
// scissor discipline; a draw is additionally subject to program, VAO, blend,
// depth/stencil, cull, color mask, viewport, sampler and sRGB-encode state —
// the comprehensive save/restore stock FlCompositorOpenGL uses, plus the
// ones a draw adds over a blit.)
static void hdr_present_draw(FlCompositorHDR* self,
                             const FlutterLayer** layers,
                             size_t layers_count,
                             GLuint dst_fbo,
                             float present_scale,
                             size_t w,
                             size_t h) {
  gboolean is_desktop_gl = epoxy_is_desktop_gl();

  GLint saved_program = 0;
  glGetIntegerv(GL_CURRENT_PROGRAM, &saved_program);
  GLint saved_active_texture = 0;
  glGetIntegerv(GL_ACTIVE_TEXTURE, &saved_active_texture);
  glActiveTexture(GL_TEXTURE0);
  GLint saved_texture_binding = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &saved_texture_binding);
  GLint saved_sampler_binding = 0;
  glGetIntegerv(GL_SAMPLER_BINDING, &saved_sampler_binding);
  GLint saved_vao_binding = 0;
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &saved_vao_binding);
  GLint src_rgb, dst_rgb, src_alpha, dst_alpha;
  GLint equation_rgb, equation_alpha;
  if (layers_count > 1) {
    glGetIntegerv(GL_BLEND_SRC_RGB, &src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &src_alpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &dst_alpha);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &equation_rgb);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &equation_alpha);
  }
  GLint saved_draw_framebuffer_binding = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &saved_draw_framebuffer_binding);
  GLint saved_viewport[4] = {0, 0, 0, 0};
  glGetIntegerv(GL_VIEWPORT, saved_viewport);
  GLboolean saved_color_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
  glGetBooleanv(GL_COLOR_WRITEMASK, saved_color_mask);
  GLboolean saved_scissor_test = glIsEnabled(GL_SCISSOR_TEST);
  GLboolean saved_blend = glIsEnabled(GL_BLEND);
  GLboolean saved_cull_face = glIsEnabled(GL_CULL_FACE);
  GLboolean saved_depth_test = glIsEnabled(GL_DEPTH_TEST);
  GLboolean saved_stencil_test = glIsEnabled(GL_STENCIL_TEST);
  GLboolean saved_framebuffer_srgb =
      is_desktop_gl ? glIsEnabled(GL_FRAMEBUFFER_SRGB) : GL_FALSE;

  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST);
  if (is_desktop_gl) {
    // The dma-buf FBO is F16 (not an sRGB format), but leave nothing to
    // chance: the values written must stay linear, un-encoded.
    glDisable(GL_FRAMEBUFFER_SRGB);
  }
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst_fbo);
  glViewport(0, 0, w, h);

  glUseProgram(self->program);
  if (self->sdr_fallback) {
    glUniform1i(self->encode_srgb_location, GL_TRUE);
  } else {
    glUniform1f(self->scale_location, present_scale);
  }

  glBindSampler(0, 0);  // texture-object params (NEAREST), not a sampler's

  glBindVertexArray(self->vertex_array);

  // Composite every backing-store layer, stock-FlCompositorOpenGL parity:
  // the base layer fills the target opaquely; overlay layers alpha-blend at
  // their offsets. The first DMA-BUF row is at y=0, so offsets from
  // Flutter's top edge already match. Flip the sampled texcoords only.
  // Platform views are not implemented on Linux (upstream
  // flutter#41724), matching stock.
  gboolean first_layer = TRUE;
  for (size_t i = 0; i < layers_count; ++i) {
    const FlutterLayer* layer = layers[i];
    if (layer->type != kFlutterLayerContentTypeBackingStore) {
      continue;
    }
    FlFramebuffer* src =
        FL_FRAMEBUFFER(layer->backing_store->open_gl.framebuffer.user_data);
    if (first_layer) {
      glDisable(GL_BLEND);
      first_layer = FALSE;
    } else {
      glEnable(GL_BLEND);
      // Skia stores premultiplied alpha. Applying source alpha a second
      // time darkens translucent layer edges.
      glBlendEquation(GL_FUNC_ADD);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    double lx = layer->offset.x;
    double ly = layer->offset.y;
    double lw = layer->size.width;
    double lh = layer->size.height;
    // The SDR EGL window takes bottom-row-first GL pixels, unlike DMA-BUF.
    glUniform2f(self->dst_offset_location, lx / w,
                self->sdr_fallback ? 1.0 - ly / h : ly / h);
    glUniform2f(self->dst_scale_location, lw / w,
                self->sdr_fallback ? -lh / h : lh / h);
    glBindTexture(GL_TEXTURE_2D, fl_framebuffer_get_texture_id(src));
    glDrawArrays(GL_TRIANGLES, 0, 6);
  }
  glDisable(GL_BLEND);

  if (layers_count > 1) {
    glBlendEquationSeparate(equation_rgb, equation_alpha);
    glBlendFuncSeparate(src_rgb, dst_rgb, src_alpha, dst_alpha);
  }

  // Restore everything.
  glBindVertexArray(saved_vao_binding);
  glBindTexture(GL_TEXTURE_2D, saved_texture_binding);
  glBindSampler(0, saved_sampler_binding);
  glActiveTexture(saved_active_texture);
  glUseProgram(saved_program);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, saved_draw_framebuffer_binding);
  glViewport(saved_viewport[0], saved_viewport[1], saved_viewport[2],
             saved_viewport[3]);
  glColorMask(saved_color_mask[0], saved_color_mask[1], saved_color_mask[2],
              saved_color_mask[3]);
  if (saved_scissor_test) {
    glEnable(GL_SCISSOR_TEST);
  }
  if (saved_blend) {
    glEnable(GL_BLEND);
  }
  if (saved_cull_face) {
    glEnable(GL_CULL_FACE);
  }
  if (saved_depth_test) {
    glEnable(GL_DEPTH_TEST);
  }
  if (saved_stencil_test) {
    glEnable(GL_STENCIL_TEST);
  }
  if (is_desktop_gl && saved_framebuffer_srgb) {
    glEnable(GL_FRAMEBUFFER_SRGB);
  }
}

gboolean fl_compositor_hdr_uses_sdr(FlCompositorHDR* self) {
  return self->sdr_fallback;
}

void fl_compositor_hdr_composite_sdr(FlCompositorHDR* self,
                                     const FlutterLayer** layers,
                                     size_t layers_count,
                                     FlFramebuffer* framebuffer) {
  hdr_present_draw(self, layers, layers_count,
                   fl_framebuffer_get_id(framebuffer), 1.0f,
                   fl_framebuffer_get_width(framebuffer),
                   fl_framebuffer_get_height(framebuffer));
}

// Commit to the same Wayland subsurface as the standard renderer. The
// renderer handles reparenting and synchronizes the subsurface during resize.
// A single draw performs the layer composition, Y flip and luminance scaling.
gboolean fl_compositor_hdr_present_layers(FlCompositorHDR* self,
                                          const FlutterLayer** layers,
                                          size_t layers_count,
                                          gint scale) {
  if (self->sdr_fallback || self->surface == nullptr) {
    return FALSE;
  }
  if (layers_count == 0) {
    // An empty frame is transparent. Do not keep the previous pixels visible.
    wl_surface_attach(self->surface, nullptr, 0, 0);
    wl_surface_commit(self->surface);
    wl_display_flush(self->display);
    return TRUE;
  }
  const FlutterLayer* layer = layers[0];
  if (layer->type != kFlutterLayerContentTypeBackingStore ||
      layer->size.width <= 0 || layer->size.height <= 0) {
    return FALSE;
  }
  const size_t w = layer->size.width;
  const size_t h = layer->size.height;

  g_mutex_lock(&self->dispatch_mutex);
  wl_display_dispatch_queue_pending(self->display, self->queue);
  if (self->description_dirty) {
    wp_color_management_surface_v1_set_image_description(
        self->cm_surface, self->surface_desc,
        WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
    self->description_dirty = FALSE;
  }
  const float present_scale = self->present_scale;
  HdrBuffer* b = hdr_acquire_buffer(self, w, h);
  g_mutex_unlock(&self->dispatch_mutex);
  if (!b) {
    return FALSE;
  }
  hdr_present_draw(self, layers, layers_count, b->fbo, present_scale, w, h);
  // Submit before attaching. DMA-BUF implicit synchronization makes the
  // compositor wait on the GPU fence without a client-side glFinish().
  glFlush();
  if (self->viewport) {
    wp_viewport_set_source(self->viewport, 0, 0, wl_fixed_from_int(w),
                           wl_fixed_from_int(h));
    wp_viewport_set_destination(self->viewport, (w + scale - 1) / scale,
                                (h + scale - 1) / scale);
  } else {
    wl_surface_set_buffer_scale(self->surface, scale);
  }
  wl_surface_attach(self->surface, b->buffer, 0, 0);
  wl_surface_damage_buffer(self->surface, 0, 0, w, h);
  wl_surface_commit(self->surface);
  wl_display_flush(self->display);
  return TRUE;
}

// ---------------------------------------------------------------------------
// one-time Wayland setup (main thread, at construction)
// ---------------------------------------------------------------------------
static gboolean hdr_setup(FlCompositorHDR* self,
                          GdkDisplay* display,
                          FlSubsurface* subsurface) {
  self->display = gdk_wayland_display_get_wl_display(display);
  self->surface = fl_subsurface_get_surface(subsurface);
  if (!self->display || !self->surface ||
      wl_proxy_get_version(reinterpret_cast<wl_proxy*>(self->surface)) <
          WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION) {
    return FALSE;
  }

  gint64 t0 = g_get_monotonic_time();

  self->queue = wl_display_create_queue(self->display);
  if (!self->queue) {
    return FALSE;
  }
  self->registry = wl_display_get_registry(self->display);
  wl_proxy_set_queue((struct wl_proxy*)self->registry, self->queue);
  wl_registry_add_listener(self->registry, &registry_listener, self);
  wl_display_roundtrip_queue(self->display, self->queue);
  gint64 t_registry = g_get_monotonic_time();
  if (!self->dmabuf || !self->cm || self->outputs->len == 0) {
    return FALSE;
  }
  zwp_linux_dmabuf_v1_add_listener(self->dmabuf, &dmabuf_listener, self);
  wp_color_manager_v1_add_listener(self->cm, &cm_listener, self);
  // The registry roundtrip may have delivered wl_output globals before
  // wp_color_manager_v1 — attach their color-management objects now.
  for (guint i = 0; i < self->outputs->len; i++) {
    HdrOutput* o = static_cast<HdrOutput*>(g_ptr_array_index(self->outputs, i));
    if (o->cm_output == nullptr) {
      o->cm_output = wp_color_manager_v1_get_output(self->cm, o->output);
      wp_color_management_output_v1_add_listener(o->cm_output,
                                                 &cm_output_listener, o);
    }
  }
  wl_display_roundtrip_queue(self->display, self->queue);  // caps
  gint64 t_caps = g_get_monotonic_time();
  if (!self->linear_f16) {
    return FALSE;
  }
  if (!self->cap_parametric || !self->cap_set_luminances ||
      !self->cap_ext_linear || !self->cap_srgb_primaries ||
      !self->cap_perceptual) {
    g_warning(
        "FlCompositorHDR: wp_color_manager_v1 lacks required capabilities "
        "(parametric=%d set_luminances=%d ext_linear=%d srgb=%d "
        "perceptual=%d)",
        self->cap_parametric, self->cap_set_luminances, self->cap_ext_linear,
        self->cap_srgb_primaries, self->cap_perceptual);
    return FALSE;
  }

  // Initial (blocking) read of the current output's luminances, so the very
  // first present already carries the right scale — no bright flash.
  hdr_start_output_read(self);
  for (int guard = 0;
       (self->pending_desc != nullptr || self->pending_info != nullptr) &&
       guard < 8;
       guard++) {
    wl_display_roundtrip_queue(self->display, self->queue);
  }
  gint64 t_output_read = g_get_monotonic_time();
  if (self->out_max_lum == 0 || self->out_ref_lum == 0) {
    g_warning(
        "FlCompositorHDR: could not read output luminances; using SDR-neutral "
        "defaults");
    self->out_min_lum = 2000;  // 0.2 cd/m2
    self->out_max_lum = 203;
    self->out_ref_lum = 203;
    self->present_scale = 1.0f;
  }

  // Validate the actual allocation/import path and compile once on the
  // engine's EGL context before selecting F16. A missing extension must
  // fall back to ordinary EGL presentation, not leave a blank window.
  if (!fl_opengl_manager_make_current(self->opengl_manager) ||
      eglGetCurrentContext() == EGL_NO_CONTEXT || epoxy_gl_version() < 30 ||
      !epoxy_has_egl_extension(eglGetCurrentDisplay(),
                               "EGL_EXT_image_dma_buf_import") ||
      !epoxy_has_gl_extension("GL_OES_EGL_image") || !hdr_gbm_ensure(self)) {
    return FALSE;
  }
  HdrBuffer* probe = hdr_buffer_new(self, 16, 16);
  if (!probe) {
    return FALSE;
  }
  // Overlap the import with shader compilation and the roundtrip for the
  // initial surface description. No extra Wayland roundtrip per buffer.
  if (!hdr_program_ensure(self)) {
    hdr_buffer_free(probe, TRUE);
    return FALSE;
  }

  // Tag the surface extended-linear (sRGB primaries) at the output's own
  // luminance volume, blocking until the description is ready so the first
  // commit already carries it. KWin anchors extended-linear 1.0 at max_lum,
  // so pixels are pre-scaled by reference/max in the present draw: SDR white
  // (Skia linear 1.0) lands at reference nits, HDR highlights reach up to
  // max nits, brighter clamps at the panel peak.
  self->cm_surface = wp_color_manager_v1_get_surface(self->cm, self->surface);
  hdr_retag_surface(self);
  for (int guard = 0;
       (self->surface_desc_pending || probe->params) && guard < 8; guard++) {
    if (wl_display_roundtrip_queue(self->display, self->queue) < 0) {
      break;
    }
  }
  const bool imported = probe->buffer != nullptr;
  hdr_buffer_free(probe, TRUE);
  if (!imported) {
    g_warning("FlCompositorHDR: compositor rejected the F16 probe buffer");
    return FALSE;
  }
  if (self->surface_desc == nullptr) {
    g_warning("FlCompositorHDR: extended-linear image description not ready");
    return FALSE;
  }
  gint64 t_tag = g_get_monotonic_time();
  // Attach the listener only once setup is certain to succeed. Otherwise
  // the standard EGL path would retain a pointer to a discarded presenter.
  wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(self->surface), self->queue);
  wl_surface_add_listener(self->surface, &surface_listener, self);
  if (self->viewporter) {
    self->viewport =
        wp_viewporter_get_viewport(self->viewporter, self->surface);
  }
  g_debug(
      "FlCompositorHDR: setup %.2fms total "
      "(registry %.2f, caps %.2f, output-read %.2f, GL+surface+tag %.2f)",
      (t_tag - t0) / 1000.0, (t_registry - t0) / 1000.0,
      (t_caps - t_registry) / 1000.0, (t_output_read - t_caps) / 1000.0,
      (t_tag - t_output_read) / 1000.0);
  g_debug(
      "FlCompositorHDR: F16 extended-linear present active (min=%.4f max=%u "
      "ref=%u cd/m2, headroom %.2fx)",
      self->out_min_lum / 1e4, self->out_max_lum, self->out_ref_lum,
      (double)self->out_max_lum / self->out_ref_lum);

  wl_display_flush(self->display);
  return TRUE;
}

// ---------------------------------------------------------------------------
void fl_compositor_hdr_set_subsurface(FlCompositorHDR* self,
                                      FlSubsurface* subsurface) {
  // The renderer holds its frame mutex here. No raster-thread draw or
  // dispatch can be in progress and the old surface is about to be destroyed.
  g_clear_pointer(&self->cm_surface, wp_color_management_surface_v1_destroy);
  g_clear_pointer(&self->viewport, wp_viewport_destroy);
  self->surface = nullptr;
  for (guint i = 0; i < self->outputs->len; ++i) {
    static_cast<HdrOutput*>(g_ptr_array_index(self->outputs, i))->enter_order = 0;
  }
  if (subsurface == nullptr || self->sdr_fallback) {
    return;
  }

  self->surface = fl_subsurface_get_surface(subsurface);
  wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(self->surface), self->queue);
  wl_surface_add_listener(self->surface, &surface_listener, self);
  if (self->viewporter) {
    self->viewport =
        wp_viewporter_get_viewport(self->viewporter, self->surface);
  }
  self->cm_surface = wp_color_manager_v1_get_surface(self->cm, self->surface);
  self->description_dirty = TRUE;
  hdr_start_output_read(self);
}

static void fl_compositor_hdr_dispose(GObject* object) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(object);
  g_mutex_lock(&self->mutex);
  self->disposed = TRUE;
  g_mutex_unlock(&self->mutex);

  // Remove the queue source before the queue it dispatches is destroyed
  // (the source and dispose both run on the main thread, so no callback is
  // in flight).
  if (self->queue_source_id != 0) {
    g_source_remove(self->queue_source_id);
    self->queue_source_id = 0;
  }

  // Trusting make_current alone is not enough: on a window already being
  // destroyed it can report success without a context actually current, and
  // epoxy's gl* dispatch abort()s on the first call. eglGetCurrentContext is
  // core EGL, safe to call with no context current.
  gboolean have_gl = self->opengl_manager != nullptr &&
                     fl_opengl_manager_make_current(self->opengl_manager) &&
                     eglGetCurrentContext() != EGL_NO_CONTEXT;
  hdr_release_buffers(self, have_gl);
  if (have_gl) {
    if (self->program != 0) {
      glDeleteProgram(self->program);
      self->program = 0;
    }
    if (self->vertex_array != 0) {
      glDeleteVertexArrays(1, &self->vertex_array);
      self->vertex_array = 0;
    }
    if (self->vertex_buffer != 0) {
      glDeleteBuffers(1, &self->vertex_buffer);
      self->vertex_buffer = 0;
    }
  }

  if (self->pending_info) {
    wp_image_description_info_v1_destroy(self->pending_info);
    self->pending_info = nullptr;
  }
  if (self->pending_desc) {
    wp_image_description_v1_destroy(self->pending_desc);
    self->pending_desc = nullptr;
  }
  if (self->surface_desc_pending) {
    wp_image_description_v1_destroy(self->surface_desc_pending);
    self->surface_desc_pending = nullptr;
  }
  if (self->surface_desc) {
    wp_image_description_v1_destroy(self->surface_desc);
    self->surface_desc = nullptr;
  }
  if (self->cm_surface) {
    wp_color_management_surface_v1_destroy(self->cm_surface);
    self->cm_surface = nullptr;
  }
  g_clear_pointer(&self->outputs, g_ptr_array_unref);
  self->current_output = nullptr;

  if (self->viewport) {
    wp_viewport_destroy(self->viewport);
    self->viewport = nullptr;
  }
  g_clear_pointer(&self->viewporter, wp_viewporter_destroy);
  g_clear_pointer(&self->dmabuf, zwp_linux_dmabuf_v1_destroy);
  g_clear_pointer(&self->cm, wp_color_manager_v1_destroy);
  if (self->registry) {
    wl_registry_destroy(self->registry);
    self->registry = nullptr;
  }
  if (self->queue) {
    wl_event_queue_destroy(self->queue);
    self->queue = nullptr;
  }
  if (self->gbm) {
    gbm_device_destroy(self->gbm);
    self->gbm = nullptr;
  }
  if (self->drm_fd >= 0) {
    close(self->drm_fd);
    self->drm_fd = -1;
  }
  g_clear_object(&self->engine);
  g_clear_object(&self->opengl_manager);

  G_OBJECT_CLASS(fl_compositor_hdr_parent_class)->dispose(object);
}

static void fl_compositor_hdr_finalize(GObject* object) {
  FlCompositorHDR* self = FL_COMPOSITOR_HDR(object);
  g_mutex_clear(&self->mutex);
  g_mutex_clear(&self->dispatch_mutex);
  G_OBJECT_CLASS(fl_compositor_hdr_parent_class)->finalize(object);
}

static void fl_compositor_hdr_class_init(FlCompositorHDRClass* klass) {
  G_OBJECT_CLASS(klass)->dispose = fl_compositor_hdr_dispose;
  G_OBJECT_CLASS(klass)->finalize = fl_compositor_hdr_finalize;

  // Emitted on the main thread when the display EDR headroom changes (the
  // output's image description delivered new luminances — HDR toggled,
  // window moved to a different output, compositor retargeted). Read the
  // new value with fl_compositor_hdr_get_headroom_milli.
  fl_compositor_hdr_signals[SIGNAL_HEADROOM_CHANGED] = g_signal_new(
      "headroom-changed", fl_compositor_hdr_get_type(), G_SIGNAL_RUN_LAST, 0,
      nullptr, nullptr, nullptr, G_TYPE_NONE, 0);
}

static void fl_compositor_hdr_init(FlCompositorHDR* self) {
  g_mutex_init(&self->mutex);
  g_mutex_init(&self->dispatch_mutex);
  self->drm_fd = -1;
  self->present_scale = 1.0f;
  self->headroom_milli = 1000;  // 1.0x = SDR until the output is read
  self->outputs = g_ptr_array_new_with_free_func(hdr_output_free);
}

gint fl_compositor_hdr_get_headroom_milli(FlCompositorHDR* self) {
  g_return_val_if_fail(FL_IS_COMPOSITOR_HDR(self), 1000);
  return g_atomic_int_get(&self->headroom_milli);
}

// Main-loop dispatch of the private queue while no frames present. Events
// (an output's image description changing when HDR is toggled, buffer
// releases) land on the queue whenever the display socket is read — GDK's
// event source polls that fd and reads continuously — but they sit there
// until DISPATCHED, which otherwise only happens inside present_layers: a
// fully idle app would never see an ambient headroom change.
//
// This source is event-driven with no fd of its own: the queue's only
// producer is a socket read, and every socket read is preceded by a
// main-loop wake (GDK's poll on the display fd), so probing the queue at the
// top of each loop iteration cannot miss — events cannot arrive without a
// wake. The probe is wl_display_prepare_read_queue used purely as an
// emptiness test: nonzero means events are pending (dispatch); zero means
// the queue is empty and we were registered as a socket reader, which we
// cancel before returning. The register + cancel both happen inside
// prepare() — holding reader registration across the poll would deadlock
// GDK's wl_display_read_events, which waits for ALL registered readers.
typedef struct {
  GSource parent;
  FlCompositorHDR* self;  // borrowed; the source is removed in dispose
} HdrQueueSource;

static gboolean hdr_queue_source_prepare(GSource* source, gint* timeout) {
  HdrQueueSource* s = reinterpret_cast<HdrQueueSource*>(source);
  *timeout = -1;
  if (wl_display_prepare_read_queue(s->self->display, s->self->queue) != 0) {
    return TRUE;  // events pending on our queue
  }
  wl_display_cancel_read(s->self->display);
  return FALSE;
}

static gboolean hdr_queue_source_check(GSource* source) {
  return FALSE;  // no fds; prepare() is the only trigger
}

static gboolean hdr_queue_source_dispatch(GSource* source,
                                          GSourceFunc callback,
                                          gpointer user_data) {
  HdrQueueSource* s = reinterpret_cast<HdrQueueSource*>(source);
  FlCompositorHDR* self = s->self;
  g_mutex_lock(&self->dispatch_mutex);
  wl_display_dispatch_queue_pending(self->display, self->queue);
  g_mutex_unlock(&self->dispatch_mutex);
  return G_SOURCE_CONTINUE;
}

static GSourceFuncs hdr_queue_source_funcs = {
    hdr_queue_source_prepare,
    hdr_queue_source_check,
    hdr_queue_source_dispatch,
    nullptr,
    nullptr,
    nullptr,
};

FlCompositorHDR* fl_compositor_hdr_new(FlEngine* engine,
                                       GdkDisplay* display,
                                       FlSubsurface* subsurface) {
#ifdef FL_CHECK_WAYLAND_MARSHAL
  if (wl_proxy_marshal_flags == nullptr) {
    return nullptr;
  }
#endif
  if (!GDK_IS_WAYLAND_DISPLAY(display) || subsurface == nullptr) {
    return nullptr;
  }
  FlCompositorHDR* self =
      FL_COMPOSITOR_HDR(g_object_new(fl_compositor_hdr_get_type(), nullptr));
  self->engine = FL_ENGINE(g_object_ref(engine));
  self->opengl_manager =
      FL_OPENGL_MANAGER(g_object_ref(fl_engine_get_opengl_manager(engine)));
  if (!hdr_setup(self, display, subsurface)) {
    g_object_unref(self);
    return nullptr;
  }
  GSource* queue_source =
      g_source_new(&hdr_queue_source_funcs, sizeof(HdrQueueSource));
  reinterpret_cast<HdrQueueSource*>(queue_source)->self = self;
  g_source_set_name(queue_source, "FlCompositorHDR Wayland queue");
  self->queue_source_id = g_source_attach(queue_source, nullptr);
  g_source_unref(queue_source);
  return self;
}
