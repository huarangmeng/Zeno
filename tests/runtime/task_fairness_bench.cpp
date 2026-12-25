// Build with: c++ -std=c++17 task_fairness_bench.cpp libzeno-runtime.a -pthread
#include "include/task.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
struct Burst {
  zeno_runtime_task_scheduler *scheduler;
  std::atomic<bool> started{false}, go{false}, done{false};
  int ticks = 0;
};
struct Marker {
  Burst *burst;
  Clock::time_point posted;
  long long latency = 0;
  int overtaken = 0;
};
static int gate(void *ctx) noexcept {
  auto &b = *static_cast<Burst *>(ctx);
  b.started = true;
  while (!b.go.load()) std::this_thread::yield();
  return 1;
}
static int record(void *ctx) noexcept {
  auto &m = *static_cast<Marker *>(ctx);
  m.overtaken = m.burst->ticks;
  m.latency = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-m.posted).count();
  return 1;
}
static int inject(void *ctx) noexcept {
  auto &b = *static_cast<Burst *>(ctx);
  if (++b.ticks < 4096) {
    auto *next = zeno_runtime_task_spawn(b.scheduler, inject, ctx);
    assert(next);
    zeno_runtime_task_release(next);
  } else b.done = true;
  return 1;
}
int main() {
  Burst b{zeno_runtime_task_scheduler_create(1, 0)};
  assert(b.scheduler);
  auto *block = zeno_runtime_task_spawn(b.scheduler, gate, &b);
  assert(block);
  while (!b.started.load()) std::this_thread::yield();
  std::vector<Marker> markers(128);
  std::vector<zeno_runtime_task *> handles;
  for (auto &m : markers) {
    m.burst = &b;
    m.posted = Clock::now();
    handles.push_back(zeno_runtime_task_spawn(b.scheduler, record, &m));
    assert(handles.back());
  }
  auto *chain = zeno_runtime_task_spawn(b.scheduler, inject, &b);
  assert(chain);
  auto start = Clock::now();
  b.go = true;
  for (auto *h : handles) {
    int status = zeno_runtime_task_wait(h);
    assert(status == 0);
    zeno_runtime_task_release(h);
  }
  while (!b.done.load()) std::this_thread::yield();
  double seconds = std::chrono::duration<double>(Clock::now()-start).count();
  std::sort(markers.begin(), markers.end(), [](auto &a, auto &c){ return a.latency < c.latency; });
  int worst = 0;
  for (auto &m : markers) worst = std::max(worst, m.overtaken);
  // A single gated worker processes the old batch before the chain's second task.
  assert(worst <= 1);
  std::printf("marker_p99_ns=%lld marker_max_ns=%lld max_overtakes=%d tasks_per_sec=%.0f\n",
              markers[126].latency, markers.back().latency, worst, (4096+128)/seconds);
  zeno_runtime_task_release(chain);
  zeno_runtime_task_release(block);
  zeno_runtime_task_scheduler_release(b.scheduler);
}
