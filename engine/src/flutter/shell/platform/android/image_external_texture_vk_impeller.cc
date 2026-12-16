// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "flutter/shell/platform/android/image_external_texture_vk_impeller.h"

#include <cstdint>
#include <memory>

#include "flutter/fml/closure.h"
#include "flutter/fml/logging.h"
#include "flutter/fml/unique_fd.h"
#include "flutter/impeller/core/formats.h"
#include "flutter/impeller/core/gpu_submission_tracker.h"
#include "flutter/impeller/core/texture_descriptor.h"
#include "flutter/impeller/display_list/aiks_context.h"
#include "flutter/impeller/display_list/dl_image_impeller.h"
#include "flutter/impeller/renderer/backend/vulkan/android/ahb_texture_source_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/capabilities_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/command_buffer_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/command_queue_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/queue_vk.h"
#include "flutter/impeller/renderer/backend/vulkan/texture_vk.h"
#include "flutter/impeller/toolkit/android/hardware_buffer.h"

namespace flutter {

namespace {

namespace vk = impeller::vk;

using Semaphore = impeller::SharedHandleVK<vk::Semaphore>;

bool SupportsSyncFD(const impeller::ContextVK& context) {
  return impeller::CapabilitiesVK::Cast(*context.GetCapabilities())
      .SupportsExternalSemaphoreExtensions();
}

// Import the producer's sync FD for a GPU-side wait. Vulkan only takes
// ownership on success. Leave the FD intact for the CPU fallback otherwise.
Semaphore ImportAcquireFence(const impeller::ContextVK& context,
                             fml::UniqueFD& fd) {
  if (!fd.is_valid() || !SupportsSyncFD(context)) {
    return nullptr;
  }
  const auto& device = context.GetDevice();
  auto [result, semaphore] = device.createSemaphoreUnique({});
  if (result != vk::Result::eSuccess) {
    return nullptr;
  }
  vk::ImportSemaphoreFdInfoKHR info;
  info.semaphore = semaphore.get();
  info.flags = vk::SemaphoreImportFlagBitsKHR::eTemporary;
  info.handleType = vk::ExternalSemaphoreHandleTypeFlagBits::eSyncFd;
  info.fd = fd.get();
  if (device.importSemaphoreFdKHR(info) != vk::Result::eSuccess) {
    return nullptr;
  }
  [[maybe_unused]] auto transferred = fd.release();
  return impeller::MakeSharedVK(std::move(semaphore));
}

// ContextVK owns a CommandQueueVK. Use its normal fence waiter for these
// transfers too, so images and semaphores live until the GPU is done with
// them, without polling fences or stalling the raster thread at teardown.
bool SubmitTransfer(const impeller::ContextVK& context,
                    const std::shared_ptr<impeller::CommandBuffer>& buffer,
                    const Semaphore& wait,
                    const Semaphore& signal) {
  auto queue = std::static_pointer_cast<impeller::CommandQueueVK>(
      context.GetCommandQueue());
  return queue->SubmitWithSemaphores({buffer}, wait, signal).ok();
}

constexpr vk::ImageSubresourceRange kColorSubresource = {
    vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};

// Makes release fences on Impeller's graphics queue, to which every frame's
// draws are submitted: a signal operation covers all earlier submissions on
// its queue. A release also hands each released image back to the foreign
// queue family its producer writes from.
class VKReleaseFenceMaker final : public ReleaseFenceMaker {
 public:
  explicit VKReleaseFenceMaker(std::shared_ptr<impeller::ContextVK> context)
      : context_(std::move(context)) {}

  ReleaseFence Create(const std::vector<std::shared_ptr<void>>& images,
                      bool want_fence) override {
    const vk::Device& device = context_->GetDevice();
    auto buffer = context_->CreateCommandBuffer();
    if (!buffer) {
      FML_LOG(ERROR)
          << "Could not allocate a buffer for the ownership release.";
      return ReleaseFence::Failed();
    }
    auto& command = impeller::CommandBufferVK::Cast(*buffer);
    std::vector<vk::ImageMemoryBarrier> barriers;
    barriers.reserve(images.size());
    for (const std::shared_ptr<void>& image : images) {
      if (image == nullptr) {
        continue;
      }
      auto texture = std::static_pointer_cast<impeller::TextureVK>(image);
      vk::ImageMemoryBarrier barrier;
      barrier.srcAccessMask = vk::AccessFlagBits::eShaderRead;
      barrier.oldLayout = texture->GetLayout();
      barrier.newLayout = texture->GetLayout();
      barrier.srcQueueFamilyIndex =
          context_->GetGraphicsQueue()->GetIndex().family;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
      barrier.image = texture->GetImage();
      barrier.subresourceRange = kColorSubresource;
      barriers.push_back(barrier);
      command.Track(texture);
    }
    if (!barriers.empty()) {
      command.GetCommandBuffer().pipelineBarrier(
          vk::PipelineStageFlagBits::eAllCommands,
          vk::PipelineStageFlagBits::eBottomOfPipe, {}, nullptr, nullptr,
          barriers);
    } else if (!want_fence) {
      return {};
    }

    Semaphore signal;
    if (want_fence && SupportsSyncFD(*context_)) {
      vk::StructureChain<vk::SemaphoreCreateInfo,
                         vk::ExportSemaphoreCreateInfoKHR>
          info;
      info.get<vk::ExportSemaphoreCreateInfoKHR>().handleTypes =
          vk::ExternalSemaphoreHandleTypeFlagBits::eSyncFd;
      auto [semaphore_result, semaphore] =
          device.createSemaphoreUnique(info.get());
      if (semaphore_result == vk::Result::eSuccess) {
        signal = impeller::MakeSharedVK(std::move(semaphore));
      }
    }
    if (!SubmitTransfer(*context_, buffer, nullptr, signal)) {
      FML_LOG(ERROR) << "Could not submit the ownership release.";
      // A completed earlier submission cannot stand in for the missing
      // foreign-queue ownership transfer.
      return ReleaseFence::Failed();
    }
    if (!want_fence) {
      return {};
    }

    if (signal) {
      vk::SemaphoreGetFdInfoKHR get_fd_info;
      get_fd_info.semaphore = signal->Get();
      get_fd_info.handleType = vk::ExternalSemaphoreHandleTypeFlagBits::eSyncFd;
      auto [fd_result, fd] = device.getSemaphoreFdKHR(get_fd_info);
      if (fd_result == vk::Result::eSuccess) {
        // -1 is a valid export: the work had already finished.
        return {.fd = fd};
      }
    }

    return WaitForSubmission();
  }

 private:
  ReleaseFence WaitForSubmission() const {
    const auto tracker = context_->GetSubmissionTracker();
    const uint64_t last = tracker->LatestSubmission();
    return {.poll = [tracker, last]() {
      return tracker->CompletedThrough() >= last
                 ? ReleaseFence::Status::kSignaled
                 : ReleaseFence::Status::kPending;
    }};
  }

  const std::shared_ptr<impeller::ContextVK> context_;
};

}  // namespace

ImageExternalTextureVKImpeller::ImageExternalTextureVKImpeller(
    const std::shared_ptr<impeller::ContextVK>& impeller_context,
    int64_t id,
    const fml::jni::ScopedJavaGlobalRef<jobject>& image_texture_entry,
    const std::shared_ptr<PlatformViewAndroidJNI>& jni_facade,
    ImageExternalTexture::ImageLifecycle lifecycle,
    fml::RefPtr<fml::TaskRunner> raster_task_runner)
    : ImageExternalTexture(id,
                           image_texture_entry,
                           jni_facade,
                           lifecycle,
                           std::move(raster_task_runner)),
      impeller_context_(impeller_context) {}

ImageExternalTextureVKImpeller::~ImageExternalTextureVKImpeller() {
  SetSampledHardwareBuffer(nullptr);
}

void ImageExternalTextureVKImpeller::Attach(PaintContext& context) {
  if (state_ == AttachmentState::kUninitialized) {
    // First processed frame we are attached.
    state_ = AttachmentState::kAttached;
  }
}

void ImageExternalTextureVKImpeller::Detach() {}

void ImageExternalTextureVKImpeller::ProcessFrame(PaintContext& context,
                                                  const SkRect& bounds) {
  // Prefer the direct-AHB path: if a producer pushed a raw
  // `AHardwareBuffer` via `pushHardwareBuffer`, consume it without the
  // `Image`/`HardwareBuffer` wrapping overhead. Falling through to the
  // legacy `Image` path when no raw AHB is pending keeps backward
  // compatibility with producers that still push via `pushImage`.
  AcquiredHardwareBuffer direct = AcquireLatestHardwareBuffer();
  if (direct.buffer != nullptr) {
    fml::UniqueFD acquire_fence{direct.acquire_fence_fd};
    direct.acquire_fence_fd = -1;

    // RAII: drop the transferred AHB reference on every exit. The texture
    // source holds its own reference for as long as Impeller samples it.
    fml::ScopedCleanupClosure cleanup(
        [this, direct]() { ReleaseAcquiredHardwareBuffer(direct); });
    // A buffer pushed again while on screen is still owned here; any other
    // is acquired from its producer's (foreign) queue family.
    const bool acquire_ownership = direct.buffer != sampled_hardware_buffer();
    auto texture =
        IngestHardwareBuffer(context, direct.buffer, direct.color_space,
                             acquire_ownership, std::move(acquire_fence));
    if (texture) {
      SetSampledHardwareBuffer(direct.buffer, std::move(texture),
                               direct.wants_release);
    } else {
      // Never sampled; the previous buffer stays on screen.
      if (direct.wants_release) {
        ReleaseUnsampled(direct.buffer);
      }
    }
    return;
  }

  JavaLocalRef image = AcquireLatestImage();
  if (image.is_null()) {
    return;
  }
  JavaLocalRef hardware_buffer = HardwareBufferFor(image);
  if (hardware_buffer.is_null()) {
    return;
  }
  // RAII cleanup of the Java `HardwareBuffer` wrapper. The underlying
  // `AHardwareBuffer` stays alive because Impeller's texture source holds
  // its own reference.
  fml::ScopedCleanupClosure cleanup(
      [this, &hardware_buffer]() { CloseHardwareBuffer(hardware_buffer); });
  if (IngestHardwareBuffer(context, AHardwareBufferFor(hardware_buffer),
                           /*color_space=*/-1,
                           /*acquire_ownership=*/false, fml::UniqueFD{})) {
    SetSampledHardwareBuffer(nullptr);
  }
}

std::shared_ptr<impeller::TextureVK>
ImageExternalTextureVKImpeller::IngestHardwareBuffer(
    const PaintContext& context,
    AHardwareBuffer* ahb,
    int color_space,
    bool acquire_ownership,
    fml::UniqueFD acquire_fence) {
  if (!ahb) {
    return nullptr;
  }
  std::optional<HardwareBufferKey> key =
      impeller::android::HardwareBuffer::GetSystemUniqueID(ahb);
  auto existing_image = image_lru_.FindImage(key, color_space);
  std::shared_ptr<impeller::TextureVK> texture;
  // This cache only holds images created below from TextureVK. Ask the
  // current renderer for the backing texture without another cache lookup.
  if (existing_image && context.aiks_context &&
      context.aiks_context->IsValid()) {
    if (const auto* image = existing_image->asImpellerImage()) {
      texture = std::static_pointer_cast<impeller::TextureVK>(
          image->GetImpellerTexture(context.aiks_context->GetContentContext()));
    }
  }

  if (texture == nullptr) {
    existing_image.reset();
    auto hb_desc = impeller::android::HardwareBuffer::Describe(ahb);
    if (!hb_desc.has_value()) {
      return nullptr;
    }
    auto texture_source = std::make_shared<impeller::AHBTextureSourceVK>(
        impeller_context_, ahb, hb_desc.value(), color_space);
    if (!texture_source->IsValid()) {
      FML_LOG(ERROR) << "IngestHardwareBuffer (texture id=" << Id()
                     << "): AHBTextureSourceVK invalid; import failed "
                        "(check Vulkan validation layers).";
      return nullptr;
    }
    texture = std::make_shared<impeller::TextureVK>(impeller_context_,
                                                    texture_source);
  }

  // Ordinary Android Images already wait for their producer in Java.
  // On a cache hit their layout is unchanged, with no work to submit.
  if (existing_image && !acquire_ownership && !acquire_fence.is_valid() &&
      texture->GetLayout() == vk::ImageLayout::eShaderReadOnlyOptimal) {
    dl_image_ = existing_image;
    return texture;
  }
  auto buffer = impeller_context_->CreateCommandBuffer();
  if (!buffer) {
    return nullptr;
  }
  auto& buffer_vk = impeller::CommandBufferVK::Cast(*buffer);
  buffer_vk.Track(texture);
  auto wait = ImportAcquireFence(*impeller_context_, acquire_fence);
  if (acquire_fence.is_valid() &&
      !WaitOnAndCloseSyncFd(acquire_fence.release())) {
    return nullptr;
  }

  if (acquire_ownership) {
    // Take the image from the producer's queue family. The contents of an
    // AHardwareBuffer acquired from the foreign queue family survive the
    // transition from UNDEFINED.
    vk::ImageMemoryBarrier barrier;
    barrier.dstAccessMask = vk::AccessFlagBits::eShaderRead;
    barrier.oldLayout = vk::ImageLayout::eUndefined;
    barrier.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    barrier.dstQueueFamilyIndex =
        impeller_context_->GetGraphicsQueue()->GetIndex().family;
    barrier.image = texture->GetImage();
    barrier.subresourceRange = kColorSubresource;
    buffer_vk.GetCommandBuffer().pipelineBarrier(
        vk::PipelineStageFlagBits::eTopOfPipe,
        vk::PipelineStageFlagBits::eFragmentShader, {}, nullptr, nullptr,
        barrier);
    texture->SetLayoutWithoutEncoding(vk::ImageLayout::eShaderReadOnlyOptimal);
  } else {
    // Transition the layout to shader read. On cache hit the image is
    // already in SHADER_READ_ONLY_OPTIMAL and Impeller's SetLayout call
    // is effectively a no-op.
    impeller::BarrierVK barrier;
    barrier.cmd_buffer = buffer_vk.GetCommandBuffer();
    barrier.src_access = vk::AccessFlagBits::eColorAttachmentWrite |
                         vk::AccessFlagBits::eTransferWrite;
    barrier.src_stage = vk::PipelineStageFlagBits::eColorAttachmentOutput |
                        vk::PipelineStageFlagBits::eTransfer;
    barrier.dst_access = vk::AccessFlagBits::eShaderRead;
    barrier.dst_stage = vk::PipelineStageFlagBits::eFragmentShader;
    barrier.new_layout = vk::ImageLayout::eShaderReadOnlyOptimal;
    if (!texture->SetLayout(barrier)) {
      return nullptr;
    }
  }

  if (!SubmitTransfer(*impeller_context_, buffer, wait, nullptr)) {
    return nullptr;
  }

  if (existing_image != nullptr) {
    dl_image_ = existing_image;
  } else {
    dl_image_ = impeller::DlImageImpeller::Make(texture);
    if (key.has_value()) {
      image_lru_.AddImage(dl_image_, key.value(), color_space);
    }
  }
  return texture;
}

std::unique_ptr<ReleaseFenceMaker>
ImageExternalTextureVKImpeller::CreateReleaseFenceMaker() {
  return std::make_unique<VKReleaseFenceMaker>(impeller_context_);
}

}  // namespace flutter
