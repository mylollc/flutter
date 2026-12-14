// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/impeller/toolkit/android/surface_transaction.h"

#include <android/data_space.h>

#include <atomic>

#include "flutter/impeller/toolkit/android/hardware_buffer.h"
#include "flutter/impeller/toolkit/android/surface_control.h"
#include "impeller/base/validation.h"

namespace impeller::android {

namespace {
// App-declared HDR/SDR headroom for the onscreen extended-range surface,
// consumed by SetContents' ASurfaceTransaction_setExtendedRangeBrightness call
// and its buffer dataspace (extended range only above 1.0). Defaults to 1.0
// (SDR), so non-HDR apps are unaffected. The embedder sets it
// (FlutterRenderer.setHdrHeadroom -> FlutterJNI ->
// SetExtendedRangeBrightnessRatio) to the display headroom it is rendering HDR
// content against. Atomic: written on the platform thread, read on the raster
// thread at present time.
//
// Android exposes a single onscreen surface and the HDR/SDR headroom is a
// display-level property, so a module-level value (rather than per-surface
// threading through the raster-thread-owned swapchain) is sufficient.
std::atomic<float> g_extended_range_brightness_ratio{1.0f};
}  // namespace

void SetExtendedRangeBrightnessRatio(float ratio) {
  // HDR/SDR ratios are >= 1.0 by definition; clamp so a stray value never
  // signals an invalid (SDR-shrinking) range to the compositor.
  g_extended_range_brightness_ratio.store(ratio < 1.0f ? 1.0f : ratio,
                                          std::memory_order_relaxed);
}

float GetExtendedRangeBrightnessRatio() {
  return g_extended_range_brightness_ratio.load(std::memory_order_relaxed);
}

SurfaceTransaction::SurfaceTransaction()
    : transaction_(WrappedSurfaceTransaction{
          GetProcTable().ASurfaceTransaction_create(), /*owned=*/true,
          /*publish_callback=*/nullptr}) {}

SurfaceTransaction::SurfaceTransaction(ASurfaceTransaction* transaction,
                                       std::function<void()> publish_callback)
    : transaction_(WrappedSurfaceTransaction{transaction, /*owned=*/false,
                                             std::move(publish_callback)}) {}

SurfaceTransaction::~SurfaceTransaction() = default;

bool SurfaceTransaction::IsValid() const {
  return transaction_.is_valid();
}

struct TransactionInFlightData {
  SurfaceTransaction::OnCompleteCallback callback;
};

bool SurfaceTransaction::Apply(OnCompleteCallback callback) {
  if (!IsValid()) {
    return false;
  }

  if (!callback) {
    callback = [](auto) {};
  }

  const auto& proc_table = GetProcTable();

  auto data = std::make_unique<TransactionInFlightData>();
  data->callback = callback;
  proc_table.ASurfaceTransaction_setOnComplete(
      transaction_.get().tx,  //
      data.release(),         //
      [](void* context, ASurfaceTransactionStats* stats) -> void {
        auto data = reinterpret_cast<TransactionInFlightData*>(context);
        data->callback(stats);
        delete data;
      });
  // If the transaction was created in Java, then it must be applied in
  // the Java PlatformViewController and not as a part of the engine render
  // loop.
  if (!transaction_.get().owned) {
    // All native writes into the transaction are done at this point. Hand it
    // back to Java, which owns applying it.
    std::function<void()> publish_cb = transaction_.get().publish_callback;
    transaction_.reset();
    if (publish_cb) {
      publish_cb();
    }
    return true;
  }

  proc_table.ASurfaceTransaction_apply(transaction_.get().tx);

  // Transactions may not be applied over and over.
  transaction_.reset();
  return true;
}

bool SurfaceTransaction::SetContents(const SurfaceControl* control,
                                     const HardwareBuffer* buffer,
                                     fml::UniqueFD acquire_fence) {
  if (control == nullptr || buffer == nullptr) {
    VALIDATION_LOG << "Invalid control or buffer.";
    return false;
  }
  GetProcTable().ASurfaceTransaction_setBuffer(
      transaction_.get().tx,                                   //
      control->GetHandle(),                                    //
      buffer->GetHandle(),                                     //
      acquire_fence.is_valid() ? acquire_fence.release() : -1  //
  );

  // For F16 buffers, set the ExtendedSRGB dataspace while the app declares
  // HDR content (an HDR/SDR ratio above 1.0, SetExtendedRangeBrightnessRatio)
  // so the compositor preserves values outside [0,1] (HDR/EDR headroom). This
  // is the Android equivalent of iOS/macOS kCGColorSpaceExtendedSRGB.
  //
  // Otherwise label the buffer plain sRGB. For [0,1] values the two are the
  // same (BT.709 primaries, sRGB transfer), so SDR content looks the same,
  // but an extended-range label is what some compositors key HDR mode on:
  // Samsung One UI switches the panel to HDR mode and dims the layer's SDR
  // white to reserve headroom whenever the label says extended range, even
  // with nothing brighter than SDR white on screen (OLYM-1122: a dim app on
  // a Galaxy S23). The dataspace is per-buffer state, so the label follows
  // the ratio frame by frame with no swapchain work.
  static bool logged_once = false;
  const bool is_f16 = buffer->GetDescriptor().format ==
                      HardwareBufferFormat::kR16G16B16A16Float;
  const bool ds_available =
      GetProcTable().ASurfaceTransaction_setBufferDataSpace.IsAvailable();
  const float erb_ratio = GetExtendedRangeBrightnessRatio();
  const bool extended_range = erb_ratio > 1.0f;

  if (is_f16 && ds_available) {
    GetProcTable().ASurfaceTransaction_setBufferDataSpace(
        transaction_.get().tx,  //
        control->GetHandle(),   //
        extended_range ? ADATASPACE_SCRGB  // gamma-encoded ExtendedSRGB
                       : ADATASPACE_SRGB   // SDR content only
    );
  }

  // Signal extended-range brightness to the compositor (API 34+). Without
  // this, ADATASPACE_SCRGB values >1.0 are NOT displayed brighter — the
  // compositor defaults to a 1.0 HDR/SDR ratio (SDR only).
  //
  // The ratio is the app-declared HDR/SDR headroom
  // (SetExtendedRangeBrightnessRatio), i.e. the display headroom the embedder
  // is rendering its HDR content against. The compositor maps the F16 buffer's
  // [1.0, ratio] range onto the panel's available headroom. Defaults to 1.0
  // (SDR) until the embedder declares one.
  const bool erb_available =
      GetProcTable()
          .ASurfaceTransaction_setExtendedRangeBrightness.IsAvailable();
  if (is_f16 && erb_available) {
    GetProcTable().ASurfaceTransaction_setExtendedRangeBrightness(
        transaction_.get().tx,  //
        control->GetHandle(),   //
        erb_ratio,              // currentBufferRatio
        erb_ratio               // desiredRatio
    );
  }

  if (!logged_once) {
    FML_LOG(INFO) << "SetContents: format=" << (is_f16 ? "F16" : "RGBA8")
                  << ", setBufferDataSpace available=" << ds_available
                  << ", dataspace="
                  << (is_f16 ? (extended_range ? "SCRGB" : "SRGB") : "default")
                  << ", setExtendedRangeBrightness available=" << erb_available
                  << ", extendedRange=" << erb_ratio;
    logged_once = true;
  }

  return true;
}

bool SurfaceTransaction::SetBackgroundColor(const SurfaceControl& control,
                                            const Color& color) {
  if (!IsValid() || !control.IsValid()) {
    return false;
  }
  GetProcTable().ASurfaceTransaction_setColor(transaction_.get().tx,  //
                                              control.GetHandle(),    //
                                              color.red,              //
                                              color.green,            //
                                              color.blue,             //
                                              color.alpha,            //
                                              ADATASPACE_SRGB_LINEAR  //
  );
  return true;
}

bool SurfaceTransaction::SetParent(const SurfaceControl& control,
                                   const SurfaceControl* new_parent) {
  if (!IsValid() || !control.IsValid()) {
    return false;
  }
  if (new_parent && !new_parent->IsValid()) {
    return false;
  }
  GetProcTable().ASurfaceTransaction_reparent(
      transaction_.get().tx,                                     //
      control.GetHandle(),                                       //
      new_parent == nullptr ? nullptr : new_parent->GetHandle()  //
  );
  return true;
}

bool SurfaceTransaction::IsAvailableOnPlatform() {
  return GetProcTable().IsValid() &&
         GetProcTable().ASurfaceTransaction_create.IsAvailable();
}

}  // namespace impeller::android
