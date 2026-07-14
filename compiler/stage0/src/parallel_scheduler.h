#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace zeno::stage0 {

struct ParallelDiagnostic {
  std::string package;
  std::string file;
  std::uint64_t offset = 0;
  std::string code;
  std::string severity;
  std::string message;

  bool operator==(const ParallelDiagnostic &) const = default;
};

struct ParallelTaskResult {
  bool success = true;
  std::vector<ParallelDiagnostic> diagnostics;
};

struct ParallelTask {
  std::string package;
  std::vector<std::string> dependencies;
  std::function<ParallelTaskResult()> execute;
};

struct ParallelSchedulerOptions {
  // Zero selects std::thread::hardware_concurrency(), with a minimum of one.
  std::size_t workerCount = 0;
};

enum class ParallelScheduleStatus : std::uint8_t {
  Succeeded,
  Failed,
  InvalidGraph,
};

struct ParallelScheduleResult {
  ParallelScheduleStatus status = ParallelScheduleStatus::Succeeded;
  std::vector<std::string> startedPackages;
  std::vector<std::string> completedPackages;
  std::vector<std::string> skippedPackages;
  std::vector<ParallelDiagnostic> diagnostics;

  [[nodiscard]] bool succeeded() const {
    return status == ParallelScheduleStatus::Succeeded;
  }
};

// Executes a package dependency DAG. Packages are drawn from a stable lexical
// ready queue. Once a task reports failure, no further package is dispatched;
// packages already running are allowed to finish and are joined before return.
[[nodiscard]] ParallelScheduleResult
scheduleParallel(const std::vector<ParallelTask> &tasks,
                 ParallelSchedulerOptions options = {});

} // namespace zeno::stage0
