#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace zeno::stage0 {

struct IncrementalCacheDependency {
  std::string identity;
  std::string fingerprint;

  bool operator==(const IncrementalCacheDependency &) const = default;
};

struct IncrementalCacheKey {
  std::string sourceFingerprint;
  std::string manifestFingerprint;
  std::string targetTriple;
  std::string profile;
  std::string compilerIdentity;
  std::string abiFingerprint;
  std::string trustFingerprint;
  std::string lockFingerprint;
  std::string buildMode;
  std::vector<IncrementalCacheDependency> dependencies;

  bool operator==(const IncrementalCacheKey &) const = default;
};

struct IncrementalCacheDiagnostic {
  std::string package;
  std::string file;
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
  std::string code;
  std::string severity;
  std::string stage;
  std::string message;
  std::vector<std::string> notes;

  bool operator==(const IncrementalCacheDiagnostic &) const = default;
};

struct IncrementalCacheEntry {
  std::string interfaceSummary;
  std::vector<std::uint8_t> artifact;
  std::vector<IncrementalCacheDiagnostic> diagnostics;

  bool operator==(const IncrementalCacheEntry &) const = default;
};

enum class IncrementalCacheLookupStatus : std::uint8_t {
  Hit,
  Miss,
  Corrupt,
  InvalidKey,
  IoError,
};

struct IncrementalCacheLookup {
  IncrementalCacheLookupStatus status = IncrementalCacheLookupStatus::Miss;
  std::string fingerprint;
  std::optional<IncrementalCacheEntry> entry;
  std::string message;

  [[nodiscard]] bool hit() const {
    return status == IncrementalCacheLookupStatus::Hit && entry.has_value();
  }
};

enum class IncrementalCacheStoreStatus : std::uint8_t {
  Stored,
  AlreadyPresent,
  InvalidKey,
  IoError,
};

struct IncrementalCacheStoreResult {
  IncrementalCacheStoreStatus status = IncrementalCacheStoreStatus::IoError;
  std::string fingerprint;
  std::string message;

  [[nodiscard]] bool accepted() const {
    return status == IncrementalCacheStoreStatus::Stored ||
           status == IncrementalCacheStoreStatus::AlreadyPresent;
  }
};

class IncrementalCache {
public:
  explicit IncrementalCache(std::filesystem::path root);

  [[nodiscard]] IncrementalCacheLookup
  lookup(const IncrementalCacheKey &key) const;

  [[nodiscard]] IncrementalCacheStoreResult
  store(const IncrementalCacheKey &key, IncrementalCacheEntry entry) const;

  [[nodiscard]] bool erase(const IncrementalCacheKey &key,
                           std::string *error = nullptr) const;

  [[nodiscard]] std::filesystem::path
  objectPath(const IncrementalCacheKey &key) const;

  [[nodiscard]] static std::string
  fingerprint(const IncrementalCacheKey &key);

private:
  std::filesystem::path root_;
};

} // namespace zeno::stage0
