# Wayland protocol bindings

The HDR presentation path in `fl_compositor_hdr.cc` uses linux-dmabuf,
viewporter and color-management. The GTK embedder links wayland-client
directly. The generated protocol bindings require the Wayland 1.20
`wl_proxy_marshal_flags` function. When building against a 1.18 sysroot
the HDR compositor uses a weak reference and checks it at startup, so older
libraries can still use the standard Wayland renderer.

The generated files (`*-client-protocol.h` and `*-protocol.c`) are from
the [wayland-protocols repository](https://gitlab.freedesktop.org/wayland/wayland-protocols).
Linux-dmabuf and viewporter come from the stable set and color-management
from staging/color-management (v1). Regenerate with:

       wayland-scanner client-header <proto>.xml <proto>-client-protocol.h
       wayland-scanner private-code  <proto>.xml <proto>-protocol.c

All files carry their upstream MIT copyright notices.
