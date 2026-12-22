#include "../src/parallel_scheduler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace zeno::stage0;
using namespace std::chrono_literals;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

void updateMaximum(std::atomic<int> &maximum, int candidate) {
  auto current = maximum.load();
  while (current < candidate &&
         !maximum.compare_exchange_weak(current, candidate)) {
  }
}

void testDependencyDagRunsConcurrentlyAndDeterministically() {
  std::mutex gateMutex;
  std::condition_variable gate;
  int rootsAtGate = 0;
  std::atomic<int> active{0};
  std::atomic<int> maximumActive{0};
  std::atomic<bool> coreDone{false};
  std::atomic<bool> utilDone{false};
  std::atomic<bool> libraryDone{false};

  const auto root = [&](std::atomic<bool> &done, std::string package,
                        ParallelDiagnostic diagnostic) {
    return ParallelTask{std::move(package), {}, [&, diagnostic] {
                          const auto now = active.fetch_add(1) + 1;
                          updateMaximum(maximumActive, now);
                          {
                            std::unique_lock lock(gateMutex);
                            ++rootsAtGate;
                            gate.notify_all();
                            gate.wait(lock, [&] { return rootsAtGate == 2; });
                          }
                          active.fetch_sub(1);
                          done.store(true);
                          return ParallelTaskResult{true, {diagnostic}};
                        }};
  };

  std::vector<ParallelTask> tasks;
  tasks.push_back({"app", {"library", "util"}, [&] {
                     expect(libraryDone.load() && utilDone.load(),
                            "app must run only after all dependencies");
                     return ParallelTaskResult{};
                   }});
  tasks.push_back(root(utilDone, "util",
                       {"z-package", "Z.zn", 9, "E0009", "warning", "z"}));
  tasks.push_back({"library", {"core"}, [&] {
                     expect(coreDone.load(),
                            "library must run after core completes");
                     libraryDone.store(true);
                     return ParallelTaskResult{
                         true,
                         {{"a-package", "B.zn", 8, "E0002", "warning", "b"},
                          {"a-package", "A.zn", 8, "E0002", "warning", "a"},
                          {"a-package", "A.zn", 3, "E0003", "warning", "c"}}};
                   }});
  tasks.push_back(root(coreDone, "core",
                       {"a-package", "A.zn", 3, "E0001", "warning", "d"}));

  const auto result = scheduleParallel(tasks, {.workerCount = 2});
  expect(result.succeeded(), "valid DAG should succeed");
  expect(maximumActive.load() >= 2,
         "at least two worker callbacks must overlap in real time");
  expect(result.startedPackages ==
             std::vector<std::string>({"app", "core", "library", "util"}),
         "reported packages should have stable lexical order");
  expect(result.completedPackages == result.startedPackages,
         "every successful package should be completed");
  expect(result.skippedPackages.empty(), "successful DAG should skip nothing");
  expect(result.diagnostics.size() == 5,
         "all task diagnostics should be preserved");
  expect(result.diagnostics[0].code == "E0001" &&
             result.diagnostics[1].code == "E0003" &&
             result.diagnostics[2].file == "A.zn" &&
             result.diagnostics[3].file == "B.zn" &&
             result.diagnostics[4].package == "z-package",
         "diagnostics must sort by package/file/offset/code");
}

void testFailureStopsDispatchAndReclaimsStartedTasks() {
  std::atomic<bool> slowStarted{false};
  std::atomic<bool> slowFinished{false};
  std::atomic<bool> neverStarted{false};

  std::vector<ParallelTask> tasks;
  tasks.push_back({"a-fail", {}, [&] {
                     while (!slowStarted.load())
                       std::this_thread::yield();
                     return ParallelTaskResult{
                         false,
                         {{"failure", "Z.zn", 20, "E2000", "error", "late"},
                          {"failure", "A.zn", 2, "E1000", "error", "first"}}};
                   }});
  tasks.push_back({"b-slow", {}, [&] {
                     slowStarted.store(true);
                     std::this_thread::sleep_for(60ms);
                     slowFinished.store(true);
                     return ParallelTaskResult{};
                   }});
  tasks.push_back({"c-never", {}, [&] {
                     neverStarted.store(true);
                     return ParallelTaskResult{};
                   }});
  tasks.push_back({"d-dependent", {"b-slow"}, [&] {
                     neverStarted.store(true);
                     return ParallelTaskResult{};
                   }});

  const auto result = scheduleParallel(tasks, {.workerCount = 2});
  expect(result.status == ParallelScheduleStatus::Failed,
         "task failure should fail the schedule");
  expect(slowFinished.load(),
         "scheduler must join an already started task before returning");
  expect(!neverStarted.load(),
         "scheduler must stop dispatching new work after failure");
  expect(result.startedPackages ==
             std::vector<std::string>({"a-fail", "b-slow"}),
         "only tasks dispatched before failure should be started");
  expect(result.completedPackages == result.startedPackages,
         "all started tasks must be reclaimed and completed");
  expect(result.skippedPackages ==
             std::vector<std::string>({"c-never", "d-dependent"}),
         "unissued tasks should be reported deterministically");
  expect(result.diagnostics.size() == 2 &&
             result.diagnostics.front().file == "A.zn",
         "failure diagnostics should use stable source order");
}

void testConfiguredSingleWorkerUsesStableReadyOrder() {
  std::vector<std::string> executionOrder;
  const auto task = [&](std::string package) {
    const auto identity = package;
    return ParallelTask{std::move(package), {}, [&, identity] {
                          executionOrder.push_back(identity);
                          return ParallelTaskResult{};
                        }};
  };

  const auto result = scheduleParallel(
      {task("zeta"), task("alpha"), task("middle")}, {.workerCount = 1});
  expect(result.succeeded(), "single-worker schedule should succeed");
  expect(executionOrder ==
             std::vector<std::string>({"alpha", "middle", "zeta"}),
         "configured single worker must consume the stable lexical ready queue");
}

void testGraphValidationRejectsAllMalformedShapes() {
  std::atomic<int> executions{0};
  const auto callback = [&] {
    executions.fetch_add(1);
    return ParallelTaskResult{};
  };

  const auto duplicate = scheduleParallel(
      {{"same", {}, callback}, {"same", {}, callback}}, {.workerCount = 4});
  expect(duplicate.status == ParallelScheduleStatus::InvalidGraph &&
             duplicate.diagnostics.front().code == "PS0001",
         "duplicate package nodes must be rejected before execution");

  const auto missing = scheduleParallel(
      {{"app", {"absent"}, callback}}, {.workerCount = 4});
  expect(missing.status == ParallelScheduleStatus::InvalidGraph &&
             missing.diagnostics.front().code == "PS0002",
         "missing dependencies must be rejected before execution");

  const auto cycle = scheduleParallel(
      {{"a", {"c"}, callback}, {"b", {"a"}, callback},
       {"c", {"b"}, callback}},
      {.workerCount = 4});
  expect(cycle.status == ParallelScheduleStatus::InvalidGraph &&
             cycle.diagnostics.size() == 3 &&
             std::all_of(cycle.diagnostics.begin(), cycle.diagnostics.end(),
                         [](const auto &diagnostic) {
                           return diagnostic.code == "PS0003";
                         }),
         "dependency cycles must identify blocked package nodes");
  expect(executions.load() == 0,
         "invalid graphs must never invoke package callbacks");
}

} // namespace

int main() {
  try {
    testDependencyDagRunsConcurrentlyAndDeterministically();
    testFailureStopsDispatchAndReclaimsStartedTasks();
    testConfiguredSingleWorkerUsesStableReadyOrder();
    testGraphValidationRejectsAllMalformedShapes();
    std::cout << "parallel_scheduler_test: PASS\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "parallel_scheduler_test: FAIL: " << error.what() << '\n';
    return 1;
  }
}
