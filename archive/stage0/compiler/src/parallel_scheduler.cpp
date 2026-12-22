#include "parallel_scheduler.h"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>

namespace zeno::stage0 {
namespace {

constexpr std::string_view kGraphFile = "<package-graph>";

ParallelDiagnostic graphDiagnostic(std::string package, std::string code,
                                   std::string message) {
  return {std::move(package), std::string(kGraphFile), 0, std::move(code),
          "error", std::move(message)};
}

void sortDiagnostics(std::vector<ParallelDiagnostic> &diagnostics) {
  std::sort(diagnostics.begin(), diagnostics.end(),
            [](const auto &left, const auto &right) {
              return std::tie(left.package, left.file, left.offset, left.code,
                              left.severity, left.message) <
                     std::tie(right.package, right.file, right.offset,
                              right.code, right.severity, right.message);
            });
}

struct ValidatedGraph {
  std::map<std::string, std::size_t, std::less<>> nodeByPackage;
  std::vector<std::vector<std::size_t>> dependents;
  std::vector<std::size_t> dependencyCounts;
  std::vector<ParallelDiagnostic> diagnostics;
};

ValidatedGraph validateGraph(const std::vector<ParallelTask> &tasks) {
  ValidatedGraph graph;
  graph.dependents.resize(tasks.size());
  graph.dependencyCounts.resize(tasks.size());

  for (std::size_t index = 0; index < tasks.size(); ++index) {
    const auto &[position, inserted] =
        graph.nodeByPackage.emplace(tasks[index].package, index);
    if (!inserted) {
      graph.diagnostics.push_back(graphDiagnostic(
          tasks[index].package, "PS0001",
          "duplicate package node: " + tasks[index].package));
    }
  }

  if (!graph.diagnostics.empty()) {
    sortDiagnostics(graph.diagnostics);
    return graph;
  }

  for (std::size_t index = 0; index < tasks.size(); ++index) {
    std::set<std::string, std::less<>> uniqueDependencies;
    for (const auto &dependency : tasks[index].dependencies) {
      if (!uniqueDependencies.insert(dependency).second)
        continue;
      const auto found = graph.nodeByPackage.find(dependency);
      if (found == graph.nodeByPackage.end()) {
        graph.diagnostics.push_back(graphDiagnostic(
            tasks[index].package, "PS0002",
            "missing dependency '" + dependency + "' required by package '" +
                tasks[index].package + "'"));
        continue;
      }
      ++graph.dependencyCounts[index];
      graph.dependents[found->second].push_back(index);
    }
  }

  if (!graph.diagnostics.empty()) {
    sortDiagnostics(graph.diagnostics);
    return graph;
  }

  for (auto &dependents : graph.dependents) {
    std::sort(dependents.begin(), dependents.end(),
              [&](const auto left, const auto right) {
                return tasks[left].package < tasks[right].package;
              });
  }

  auto remainingDependencies = graph.dependencyCounts;
  std::set<std::string, std::less<>> ready;
  for (const auto &[package, index] : graph.nodeByPackage) {
    if (remainingDependencies[index] == 0)
      ready.insert(package);
  }

  std::size_t visited = 0;
  while (!ready.empty()) {
    const auto package = *ready.begin();
    ready.erase(ready.begin());
    ++visited;
    const auto index = graph.nodeByPackage.at(package);
    for (const auto dependent : graph.dependents[index]) {
      if (--remainingDependencies[dependent] == 0)
        ready.insert(tasks[dependent].package);
    }
  }

  if (visited != tasks.size()) {
    for (const auto &[package, index] : graph.nodeByPackage) {
      if (remainingDependencies[index] != 0) {
        graph.diagnostics.push_back(graphDiagnostic(
            package, "PS0003",
            "dependency cycle reaches package: " + package));
      }
    }
  }
  sortDiagnostics(graph.diagnostics);
  return graph;
}

std::size_t effectiveWorkerCount(std::size_t requested,
                                 std::size_t taskCount) {
  if (taskCount == 0)
    return 0;
  if (requested == 0)
    requested = std::thread::hardware_concurrency();
  requested = std::max<std::size_t>(requested, 1);
  return std::min(requested, taskCount);
}

} // namespace

ParallelScheduleResult scheduleParallel(const std::vector<ParallelTask> &tasks,
                                        ParallelSchedulerOptions options) {
  ParallelScheduleResult result;
  const auto graph = validateGraph(tasks);
  if (!graph.diagnostics.empty()) {
    result.status = ParallelScheduleStatus::InvalidGraph;
    result.diagnostics = graph.diagnostics;
    for (const auto &[package, index] : graph.nodeByPackage) {
      static_cast<void>(index);
      result.skippedPackages.push_back(package);
    }
    return result;
  }
  if (tasks.empty())
    return result;

  std::mutex mutex;
  std::condition_variable workAvailable;
  std::condition_variable allFinished;
  std::set<std::string, std::less<>> ready;
  auto remainingDependencies = graph.dependencyCounts;
  std::vector<bool> started(tasks.size(), false);
  std::vector<bool> completed(tasks.size(), false);
  std::vector<ParallelDiagnostic> diagnostics;
  std::size_t active = 0;
  std::size_t completedCount = 0;
  bool failed = false;
  bool stopping = false;

  for (const auto &[package, index] : graph.nodeByPackage) {
    if (remainingDependencies[index] == 0)
      ready.insert(package);
  }

  const auto worker = [&] {
    while (true) {
      std::size_t index = 0;
      {
        std::unique_lock lock(mutex);
        workAvailable.wait(lock, [&] {
          return stopping || (!failed && !ready.empty());
        });
        if (stopping)
          return;

        const auto package = *ready.begin();
        ready.erase(ready.begin());
        index = graph.nodeByPackage.at(package);
        started[index] = true;
        ++active;
      }

      ParallelTaskResult taskResult;
      try {
        if (!tasks[index].execute) {
          taskResult.success = false;
          taskResult.diagnostics.push_back(
              {tasks[index].package, kGraphFile.data(), 0, "PS1001", "error",
               "package task has no executable callback"});
        } else {
          taskResult = tasks[index].execute();
        }
      } catch (const std::exception &error) {
        taskResult.success = false;
        taskResult.diagnostics.push_back(
            {tasks[index].package, kGraphFile.data(), 0, "PS1002", "error",
             "package task threw an exception: " + std::string(error.what())});
      } catch (...) {
        taskResult.success = false;
        taskResult.diagnostics.push_back(
            {tasks[index].package, kGraphFile.data(), 0, "PS1002", "error",
             "package task threw a non-standard exception"});
      }

      {
        std::lock_guard lock(mutex);
        diagnostics.insert(diagnostics.end(),
                           std::make_move_iterator(
                               taskResult.diagnostics.begin()),
                           std::make_move_iterator(taskResult.diagnostics.end()));
        completed[index] = true;
        ++completedCount;
        --active;

        if (!taskResult.success) {
          if (taskResult.diagnostics.empty()) {
            diagnostics.push_back({tasks[index].package, kGraphFile.data(), 0,
                                   "PS1000", "error",
                                   "package task failed"});
          }
          failed = true;
        } else if (!failed) {
          for (const auto dependent : graph.dependents[index]) {
            if (--remainingDependencies[dependent] == 0)
              ready.insert(tasks[dependent].package);
          }
        }

        if (!failed && !ready.empty())
          workAvailable.notify_all();
        if ((failed && active == 0) || completedCount == tasks.size())
          allFinished.notify_one();
      }
    }
  };

  const auto workerCount =
      effectiveWorkerCount(options.workerCount, tasks.size());
  std::vector<std::thread> workers;
  workers.reserve(workerCount);
  for (std::size_t index = 0; index < workerCount; ++index)
    workers.emplace_back(worker);

  workAvailable.notify_all();
  {
    std::unique_lock lock(mutex);
    allFinished.wait(lock, [&] {
      return (failed && active == 0) || completedCount == tasks.size();
    });
    stopping = true;
  }
  workAvailable.notify_all();
  for (auto &thread : workers)
    thread.join();

  for (const auto &[package, index] : graph.nodeByPackage) {
    if (started[index])
      result.startedPackages.push_back(package);
    if (completed[index])
      result.completedPackages.push_back(package);
    if (!started[index])
      result.skippedPackages.push_back(package);
  }
  sortDiagnostics(diagnostics);
  result.diagnostics = std::move(diagnostics);
  result.status = failed ? ParallelScheduleStatus::Failed
                         : ParallelScheduleStatus::Succeeded;
  return result;
}

} // namespace zeno::stage0
