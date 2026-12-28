// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "gtest/gtest.h"

#include "flutter/shell/platform/embedder/test_utils/proc_table_replacement.h"
#include "flutter/shell/platform/linux/fl_engine_private.h"
#include "flutter/shell/platform/linux/fl_task_runner.h"
#include "flutter/shell/platform/linux/testing/linux_test.h"

#include <vector>

// MOCK_ENGINE_PROC is leaky by design.
// NOLINTBEGIN(clang-analyzer-core.StackAddressEscape)

// Test fixture that provides an engine (with a real binary messenger) and a
// main loop via the shared LinuxTest base.
class FlTaskRunnerTest : public flutter::testing::LinuxTest {};

// Builds a FlutterTask carrying the given identifier. The runner pointer is
// unused as the engine's RunTask is mocked out in these tests.
static FlutterTask make_task(uint64_t id) {
  FlutterTask task = {};
  task.runner = nullptr;
  task.task = id;
  return task;
}

// The default maximum time pump_main_loop_until waits for its predicate to
// become true before giving up.
static constexpr gint64 kDefaultPumpTimeoutMicros = 10 * G_USEC_PER_SEC;

// Iterates the default main context until either the timeout elapses or the
// predicate returns true.
template <typename Predicate>
static void pump_main_loop_until(Predicate predicate,
                                 gint64 timeout = kDefaultPumpTimeoutMicros) {
  gint64 deadline = g_get_monotonic_time() + timeout;
  while (!predicate() && g_get_monotonic_time() < deadline) {
    g_main_context_iteration(nullptr, TRUE);
  }
}

// A posted task is executed on the main loop and forwarded to the engine.
TEST_F(FlTaskRunnerTest, PostTaskExecutedOnMainLoop) {
  g_autoptr(FlTaskRunner) task_runner = fl_task_runner_new(engine);

  std::vector<uint64_t> executed;
  fl_engine_get_embedder_api(engine)->RunTask = MOCK_ENGINE_PROC(
      RunTask, ([&executed](auto engine, const FlutterTask* task) {
        executed.push_back(task->task);
        return kSuccess;
      }));

  // A target time in the past means the task is due immediately.
  fl_task_runner_post_flutter_task(task_runner, make_task(42), 0);

  pump_main_loop_until([&executed]() { return !executed.empty(); });

  ASSERT_EQ(executed.size(), 1u);
  EXPECT_EQ(executed[0], 42u);
}

// Multiple posted tasks are all executed.
TEST_F(FlTaskRunnerTest, MultipleTasksExecuted) {
  g_autoptr(FlTaskRunner) task_runner = fl_task_runner_new(engine);

  std::vector<uint64_t> executed;
  fl_engine_get_embedder_api(engine)->RunTask = MOCK_ENGINE_PROC(
      RunTask, ([&executed](auto engine, const FlutterTask* task) {
        executed.push_back(task->task);
        return kSuccess;
      }));

  fl_task_runner_post_flutter_task(task_runner, make_task(1), 0);
  fl_task_runner_post_flutter_task(task_runner, make_task(2), 0);
  fl_task_runner_post_flutter_task(task_runner, make_task(3), 0);

  pump_main_loop_until([&executed]() { return executed.size() >= 3; });

  ASSERT_EQ(executed.size(), 3u);
  EXPECT_EQ(executed[0], 1u);
  EXPECT_EQ(executed[1], 2u);
  EXPECT_EQ(executed[2], 3u);
}

// A task whose target time has not yet arrived is still eventually executed.
TEST_F(FlTaskRunnerTest, DelayedTaskExecuted) {
  g_autoptr(FlTaskRunner) task_runner = fl_task_runner_new(engine);

  gboolean executed = FALSE;
  fl_engine_get_embedder_api(engine)->RunTask = MOCK_ENGINE_PROC(
      RunTask, ([&executed](auto engine, const FlutterTask* task) {
        executed = TRUE;
        return kSuccess;
      }));

  // Schedule roughly 20ms into the future (target time is in nanoseconds).
  uint64_t target_time_nanos =
      (g_get_monotonic_time() + 20 * G_TIME_SPAN_MILLISECOND) * 1000;
  fl_task_runner_post_flutter_task(task_runner, make_task(7),
                                   target_time_nanos);

  // Not run before its time.
  EXPECT_FALSE(executed);

  pump_main_loop_until([&executed]() { return executed; });

  EXPECT_TRUE(executed);
}

// fl_task_runner_wait runs a task that is already due without needing the main
// loop.
TEST_F(FlTaskRunnerTest, WaitRunsExpiredTask) {
  g_autoptr(FlTaskRunner) task_runner = fl_task_runner_new(engine);

  std::vector<uint64_t> executed;
  fl_engine_get_embedder_api(engine)->RunTask = MOCK_ENGINE_PROC(
      RunTask, ([&executed](auto engine, const FlutterTask* task) {
        executed.push_back(task->task);
        return kSuccess;
      }));

  fl_task_runner_post_flutter_task(task_runner, make_task(99), 0);

  // The task is already due, so wait processes it and returns immediately.
  fl_task_runner_wait(task_runner, g_get_monotonic_time() + G_USEC_PER_SEC);

  ASSERT_EQ(executed.size(), 1u);
  EXPECT_EQ(executed[0], 99u);
}

struct StopWaitData {
  FlTaskRunner* task_runner;
  gint done;
};

// Repeatedly interrupts fl_task_runner_wait until the main thread signals that
// the wait has returned. Repeating guards against the interrupt arriving before
// the wait has started blocking.
static gpointer stop_wait_thread(gpointer user_data) {
  StopWaitData* data = static_cast<StopWaitData*>(user_data);
  while (g_atomic_int_get(&data->done) == 0) {
    g_usleep(10 * G_TIME_SPAN_MILLISECOND);
    fl_task_runner_stop_wait(data->task_runner);
  }
  return nullptr;
}

// fl_task_runner_stop_wait causes a blocking fl_task_runner_wait to return.
TEST_F(FlTaskRunnerTest, StopWaitInterruptsWait) {
  g_autoptr(FlTaskRunner) task_runner = fl_task_runner_new(engine);

  StopWaitData data = {task_runner, 0};
  GThread* thread = g_thread_new("stop-wait", stop_wait_thread, &data);

  // With no tasks scheduled this would otherwise block until the far-future
  // expiry time.
  gint64 start = g_get_monotonic_time();
  fl_task_runner_wait(task_runner, start + 30 * G_USEC_PER_SEC);
  gint64 elapsed = g_get_monotonic_time() - start;

  g_atomic_int_set(&data.done, 1);
  g_thread_join(thread);

  // The wait returned because of stop_wait, well before the 30s expiry.
  EXPECT_LT(elapsed, 5 * G_USEC_PER_SEC);
}

// Calling fl_task_runner_stop_wait when no wait is in progress is a no-op: the
// runner still works and a later wait runs a due task (the stray signal is not
// "remembered" to interrupt the subsequent wait).
TEST_F(FlTaskRunnerTest, StopWaitWithoutWaitIsNoOp) {
  g_autoptr(FlTaskRunner) task_runner = fl_task_runner_new(engine);

  std::vector<uint64_t> executed;
  fl_engine_get_embedder_api(engine)->RunTask = MOCK_ENGINE_PROC(
      RunTask, ([&executed](auto engine, const FlutterTask* task) {
        executed.push_back(task->task);
        return kSuccess;
      }));

  // No wait is in progress, so this should do nothing.
  fl_task_runner_stop_wait(task_runner);

  // The runner is still functional: a due task is run by a subsequent wait.
  fl_task_runner_post_flutter_task(task_runner, make_task(123), 0);
  fl_task_runner_wait(task_runner, g_get_monotonic_time() + G_USEC_PER_SEC);

  ASSERT_EQ(executed.size(), 1u);
  EXPECT_EQ(executed[0], 123u);
}

struct EngineDisposeData {
  FlTaskRunner* task_runner;
  GThread* thread;
  gint posted;
  gboolean disposed;
  gboolean posted_in_time;
};

static gpointer post_task_thread(gpointer user_data) {
  EngineDisposeData* data = static_cast<EngineDisposeData*>(user_data);
  fl_task_runner_post_flutter_task(data->task_runner, make_task(2), 0);
  g_atomic_int_set(&data->posted, 1);
  return nullptr;
}

// Does what the raster thread may do while the engine waits for it to stop:
// post a task.
static void engine_disposed_cb(gpointer user_data, GObject* engine) {
  EngineDisposeData* data = static_cast<EngineDisposeData*>(user_data);
  data->thread = g_thread_new("post-task", post_task_thread, data);
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  while (g_atomic_int_get(&data->posted) == 0 &&
         g_get_monotonic_time() < deadline) {
    g_usleep(G_TIME_SPAN_MILLISECOND);
  }
  data->posted_in_time = g_atomic_int_get(&data->posted) != 0;
  data->disposed = TRUE;
}

// A window that is closed while a task runs leaves the task runner with the
// last reference to the engine. Shutting down the engine waits for its other
// threads, so they must be able to post tasks while it does.
TEST_F(FlTaskRunnerTest, EngineReleasedByTaskAllowsPostingTasks) {
  g_autoptr(FlTaskRunner) task_runner = fl_task_runner_new(engine);

  EngineDisposeData data = {};
  data.task_runner = task_runner;
  g_object_weak_ref(G_OBJECT(engine), engine_disposed_cb, &data);

  fl_engine_get_embedder_api(engine)->RunTask = MOCK_ENGINE_PROC(
      RunTask, ([this](auto engine, const FlutterTask* task) {
        g_clear_object(&this->engine);
        return kSuccess;
      }));

  fl_task_runner_post_flutter_task(task_runner, make_task(1), 0);
  pump_main_loop_until([&data]() { return data.disposed; });

  ASSERT_TRUE(data.disposed);
  g_thread_join(data.thread);
  EXPECT_TRUE(data.posted_in_time);
}

// If the engine also held the last reference to the task runner then that is
// released while the timeout is being handled. It must not be disposed with its
// mutex locked, which GLib aborts on.
TEST_F(FlTaskRunnerTest, EngineReleasedByTaskReleasesTaskRunner) {
  FlTaskRunner* task_runner = fl_engine_get_task_runner(engine);
  g_object_add_weak_pointer(G_OBJECT(task_runner),
                            reinterpret_cast<gpointer*>(&task_runner));

  fl_engine_get_embedder_api(engine)->RunTask = MOCK_ENGINE_PROC(
      RunTask, ([this](auto engine, const FlutterTask* task) {
        g_clear_object(&this->engine);
        return kSuccess;
      }));

  fl_task_runner_post_flutter_task(task_runner, make_task(1), 0);
  pump_main_loop_until([&task_runner]() { return task_runner == nullptr; });

  EXPECT_EQ(engine, nullptr);
  EXPECT_EQ(task_runner, nullptr);
}

// NOLINTEND(clang-analyzer-core.StackAddressEscape)
