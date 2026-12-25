# Flutter 3.50.3 patch inventory

The branch `edr-3.50.3` starts at flutter/flutter `493b58a7f990b9f69491a0116208c713946ece77`. Its Dart SDK is 3.14.3. Keep the stock framework engine stamp `95122026668d749d712dbdb069255e7385e5029f` so a stock SDK and the custom host tools agree on the kernel format.

## Review scope

The previous release branch ended at [d8cc72f](https://github.com/mylollc/flutter/tree/d8cc72f3aaab932739a9f4e1ff0f8c93b6ccd3e5). The table accounts for every commit since [Flutter 3.41.2](https://github.com/flutter/flutter/tree/90673a4eef275d1a6692c26ac80d6d746d41a73a), including changes that upstream now supplies and later reversals. The [historical upstream notes](https://github.com/mylollc/flutter/blob/d8cc72f3aaab932739a9f4e1ff0f8c93b6ccd3e5/UPSTREAM-CANDIDATES.md) retain the original reports and reproductions. Upstream in this review means the 3.50.3 source tree.

| Old commit(s) | Disposition and review |
|---|---|
| `2ec3fb8` | Keep Apple half-float external textures, EDR layers and extended range through Impeller and Skia. Reuse the new wide-gamut lifecycle. Keep an 8-bit path for SDR. Skip missing platform views, and keep the iOS-specific display-link clock exception. |
| `e5284c8`, `12b1532` | Keep direct AHardwareBuffer import and release on Vulkan and GL. Guard optional APIs, use an explicit GPU fence at context unbind and never signal successful reuse on lost ownership. Retain Python 3.13 compatibility with shlex.quote. |
| `88c0dc4`, `5e8db85`, `13c1b41`, `ef3e427` | Follow the final Windows policy. Use F16 when supported, composite in extended sRGB, convert to linear scRGB once on present. Preserve the 8-bit fallback. The intermediate HDR-monitor-only policy was reversed. Restore draw state even after an empty frame. |
| `95a1e01` | Keep DirectManipulation inertia events. Check COM ownership and event cancellation. |
| `1ac43d7` | Carry destination precision and color into display lists and raster caching. Separate view metadata and reject incompatible cache hits. |
| `220f58a` | Protect registry lookups and transfer ownership of the removed wrapper to a FIFO raster task. Release synchronously only when the task cannot be posted. |
| `fb7bf14`, `451637d` | Keep the lost-context cleanup guard and suppress empty discrete scroll updates. |
| `cc4b114`, `51aaed7` | Upstream includes Vulkan AHB fence waiting and idle-at-destruction fixes (#185763 and #187477). Avoid adding a second wait. |
| `a80daf2`, `cc5b792` | Use the current Wayland subsurface implementation. Keep the opt-in HDR entry points and headroom reporting. Tag incoming Linux half-float textures as linear Display P3 and compose in linear sRGB. Handle failed imports asynchronously and fall back to SDR on persistent allocation failure. |
| `ad9c3ff` | Keep in-place menu updates so an open menu survives refresh. Require an exact native command type before reuse. Refresh tooltips, shortcuts and enabled state without redundant writes. |
| `23cd9ff` | Upstream supplies the Xcode 27 framework slicing fix (#188625). |
| `c40b49d`, `3639929`, `dc4ead3`, `67132bd` | Upstream supplies the Android HCPP scroll, detach and transaction fixes (#181009, #190612, #192606 and #192969). |
| `605be4e` | Keep the tonic debugger resume fix. Synchronize the paused-isolate regression with a rendezvous and timeout. The exit-pause flag has different semantics. |
| `792ebbb` | Drain both devicectl pipes while waiting for exit, tolerate truncated diagnostics and race cancellation against the entire operation. Apply the matching tool patch to stock SDKs that drive physical iOS devices. |
| `60f1524`, `19aedac` | Preserve the historic issue write-ups at the link above. This inventory replaces their version-specific status. |
| `e74a064`, `a0ad2b3` | Upstream fixes Windows empty-frame dimensions (#187954) and selected-state semantics (#184223). |
| `b4dfac0`, `8b604cd`, `62b672c` | Keep macOS field name/value, focused-field ancestry and the AppKit selector fix. Upstream supplies the shared restriction mapping (#190353). |
| `71fc808`, `d8cc72f` | Keep the Windows shader cache directory API. The PR merge adds no separate behavior. |

## Added on edr-3.50.3

- OLYM-19887: carry the framework's `SemanticsRole` to embedders as `FlutterSemanticsNode2.role` (appended, so the struct stays ABI-compatible). The shared desktop bridge maps `dialog` and `alertDialog` to the AX dialog roles, so a dialog is no longer a plain group on macOS and Windows. macOS describes both as AppKit's localized "dialog", because AppKit calls every `AXGroup` a "group" whatever its subrole. VoiceOver then names a dialog by its label ("Add to Album, dialog"). Upstream candidate.
- OLYM-20673: on Windows, give each engine's `egl::Manager` an ANGLE display of its own, through `EGL_PLATFORM_ANGLE_DISPLAY_KEY_ANGLE`. Without it every engine in the process shares one display, so one D3D11 device and one `StateManager11`. Since 3.50.3, ANGLE's EGL calls lock only their own display, so they no longer exclude GL calls on other threads. A second engine's `eglMakeCurrent` (a second window, such as desktop_multi_window's) then reset the draw framebuffer that the first engine's raster thread was drawing with, and the app crashed in `Framebuffer11::markAttachmentsDirty`. When a Manager shuts down, it hands its key's instance number to the next Manager that asks for the same display attributes, which takes over the display and its D3D11 device. With Skia, ANGLE puts that display's `eglTerminate` off for good (the IO thread ends with the resource context still current), so a new key for every engine would keep one more device alive for each window opened and closed. Upstream fixed the race inside ANGLE instead ([flutter/flutter#198072](https://github.com/flutter/flutter/pull/198072), merged 2026-12-08: EGL calls that take a display hold ANGLE's global mutex again; [#198054](https://github.com/flutter/flutter/pull/198054) then reverted the Direct3D multithread workaround). The fork's ANGLE (`74e3a4e`) doesn't have that fix. Once a roll brings it in, a shared display is safe again, as it was before 3.50.3, so this patch can be dropped then; until then, a rebase that drops it brings the crash back. Fork-only.
- OLYM-22339: on macOS, a text field lists its semantics node's children. AppKit shows the native `FlutterTextField`'s cell in place of the node, and the cell reported no children, so VoiceOver could reach a text field but not the clear or calendar button inside it. Upstream candidate.
- OLYM-24273: on Linux, read the desktop portal's settings without waiting for them. `fl_settings_portal_start` connected to the portal and then read six settings one after another on the main thread, with no time limit, each time an engine started. A portal that was slow to start or to answer kept the first window from appearing and froze every open window when another one opened. Settings now have their default values until the portal answers. Upstream candidate.
- OLYM-23692: the Windows task runner (`TaskRunner::TimePointFromFlutterTime`) and the GLFW event loop (`EventLoop::TimePointFromFlutterTime`) read the engine's clock before the task clock. In the old order, a pause of the thread between the two reads made the task run early by the length of the pause. A vsync task could then run before its frame's start time, and the check in `VsyncWaiter::FireCallback` ended a debug engine. Now the same pause only makes the task late. Upstream's master still has the old order in both files (checked 2026-12-24), so a rebase that drops this patch brings the quits back. Upstream candidate.

## Related history

- The earlier `OlymWinEDRSupport` work was consolidated into the Windows patch. Check the EGL configuration for 8-bit shared handles separately from the window swap chain. The D3D11 color-space selection belongs in ANGLE.
- The earlier Android experiment in [PR 2](https://github.com/mylollc/flutter/pull/2) was superseded by [PR 15](https://github.com/mylollc/flutter/pull/15), `edb96f08`. Carry the latter as a separate change because the app already declares content headroom. A value of one means SDR. Verify both transitions on hardware. This declaration is process-wide.
- The earlier Metal uniform change in [PR 3](https://github.com/mylollc/flutter/pull/3) is covered by upstream's acceptance of loose float uniforms on Metal. Keep the stock shader ABI. Upstream's HCPP changes cover the earlier transaction guard in [PR 4](https://github.com/mylollc/flutter/pull/4).
- Stock Flutter includes the LLDB synchronous-mode change (#184983, OLYM-2662). Do not reapply the old SDK patch.
- Skia `0e5d8d1` plus [608f772](https://github.com/mylollc/skia/commit/608f772974aa66e38a6f8b3b8cf68ddd9fa8a2c7) replaces `0d38303`. Keep the SkSL identifier scan within the view, including short strings and digit-only prefixes.
- ANGLE `a8d74ca` plus [74e3a4e](https://github.com/mylollc/angle/commit/74e3a4e17e11e2ad74d76cbbba955c093ccba83b) replaces `9581447`. Tag the HDR swap chain on creation. The standalone Windows DLLs and engine must use the same commit from DEPS.

## Checks for the next roll

Compare the source diff and the published binary inventory. Review alpha, negative components, highlights above SDR white, ordinary and filtered sampling, and same-size windows moving between displays. Verify that a cold machine can install each build mode without any files from an older SDK. Keep engine, host snapshot tools, graphics libraries, framework and devices on the same revisions during comparisons. Source review and successful compilation alone cannot demonstrate display luminance or frame pacing.
