// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_COMMAND_QUEUE_VK_H_
#define FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_COMMAND_QUEUE_VK_H_

#include "impeller/renderer/backend/vulkan/shared_object_vk.h"
#include "impeller/renderer/command_queue.h"

namespace impeller {

class ContextVK;

class CommandQueueVK : public CommandQueue {
 public:
  explicit CommandQueueVK(const std::weak_ptr<ContextVK>& context);

  ~CommandQueueVK() override;

  fml::Status Submit(
      const std::vector<std::shared_ptr<CommandBuffer>>& buffers,
      const CompletionCallback& completion_callback = {}) override;

  /// Same queue and completion tracking as Submit, with optional external
  /// synchronization for an Android hardware buffer ownership transfer.
  /// The semaphores remain alive until the submission completes.
  fml::Status SubmitWithSemaphores(
      const std::vector<std::shared_ptr<CommandBuffer>>& buffers,
      const SharedHandleVK<vk::Semaphore>& wait,
      const SharedHandleVK<vk::Semaphore>& signal,
      const CompletionCallback& completion_callback = {});

  SubmitResult SubmitWithReceipt(
      const std::shared_ptr<CommandBuffer>& buffer,
      const CompletionCallback& completion_callback = {}) override;

 private:
  std::weak_ptr<ContextVK> context_;

  CommandQueueVK(const CommandQueueVK&) = delete;

  CommandQueueVK& operator=(const CommandQueueVK&) = delete;
};

}  // namespace impeller

#endif  // FLUTTER_IMPELLER_RENDERER_BACKEND_VULKAN_COMMAND_QUEUE_VK_H_
