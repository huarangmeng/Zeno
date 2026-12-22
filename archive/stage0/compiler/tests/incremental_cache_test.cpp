#include "../src/incremental_cache.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace {

using namespace zeno::stage0;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

class TemporaryDirectory {
public:
  TemporaryDirectory() {
    static std::atomic<std::uint64_t> sequence{0};
    path = std::filesystem::temp_directory_path() /
           ("zeno-incremental-cache-test-" + std::to_string(::getpid()) + "-" +
            std::to_string(sequence.fetch_add(1)));
    std::filesystem::create_directories(path);
  }

  ~TemporaryDirectory() {
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
  }

  std::filesystem::path path;
};

IncrementalCacheKey key() {
  return {
      "sha256:source-v1",
      "sha256:manifest-v1",
      "aarch64-unknown-zeno",
      "hosted",
      "zeno-stage0 0.2.0+test",
      "sha256:abi-v1",
      "sha256:trust-v1",
      "sha256:lock-v1",
      "dev",
      {{"alloc", "sha256:alloc-v1"}, {"std", "sha256:std-v1"}},
  };
}

IncrementalCacheEntry entry() {
  IncrementalCacheEntry value;
  value.interfaceSummary = "app.main() -> I32";
  const std::string artifact("\0ZENO\xffOBJECT", 12);
  value.artifact.assign(artifact.begin(), artifact.end());
  value.diagnostics = {
      {"app", "src/Z.zn", 40, 2, "E0201", "error", "type-check",
       "later diagnostic", {"second note"}},
      {"app", "src/A.zn", 4, 1, "E0102", "error", "resolve",
       "first diagnostic", {"first note", "another note"}},
  };
  return value;
}

void testPersistentReopenAndDiagnosticReplay() {
  TemporaryDirectory directory;
  const auto cacheKey = key();
  const auto cacheEntry = entry();
  std::string fingerprint;
  {
    IncrementalCache cache(directory.path);
    const auto stored = cache.store(cacheKey, cacheEntry);
    expect(stored.status == IncrementalCacheStoreStatus::Stored,
           "first store should commit a cache object");
    fingerprint = stored.fingerprint;
  }

  IncrementalCache reopened(directory.path);
  const auto hit = reopened.lookup(cacheKey);
  expect(hit.hit(), "a new cache instance should hit the disk object");
  expect(hit.fingerprint == fingerprint,
         "reopened lookup should use the same content address");
  expect(hit.entry->artifact == cacheEntry.artifact,
         "binary artifact should survive reopening exactly");
  expect(hit.entry->interfaceSummary == cacheEntry.interfaceSummary,
         "the compact interface summary should survive reopening");
  expect(hit.entry->diagnostics.size() == 2 &&
             hit.entry->diagnostics[0].file == "src/A.zn" &&
             hit.entry->diagnostics[1].file == "src/Z.zn",
         "diagnostics should replay in canonical source order");
  expect(hit.entry->diagnostics[0].notes == cacheEntry.diagnostics[1].notes,
         "structured diagnostic notes should replay exactly");

  auto reordered = cacheKey;
  std::reverse(reordered.dependencies.begin(), reordered.dependencies.end());
  expect(IncrementalCache::fingerprint(reordered) == fingerprint,
         "dependency insertion order must not affect the key");
  expect(reopened.lookup(reordered).hit(),
         "a reordered dependency set should hit the same object");
}

std::vector<std::uint8_t> readBytes(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  expect(static_cast<bool>(input), "cache object should be readable in test");
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

void testDeterministicEntryBytesAndDiagnosticOrder() {
  TemporaryDirectory firstDirectory;
  TemporaryDirectory secondDirectory;
  const auto cacheKey = key();
  auto firstEntry = entry();
  auto secondEntry = firstEntry;
  std::reverse(secondEntry.diagnostics.begin(), secondEntry.diagnostics.end());

  IncrementalCache first(firstDirectory.path);
  IncrementalCache second(secondDirectory.path);
  expect(first.store(cacheKey, firstEntry).accepted(),
         "first deterministic entry should store");
  expect(second.store(cacheKey, secondEntry).accepted(),
         "reordered deterministic entry should store");

  const auto firstBytes = readBytes(first.objectPath(cacheKey));
  const auto secondBytes = readBytes(second.objectPath(cacheKey));
  expect(firstBytes == secondBytes,
         "the same key and structured entry should encode identically");

  const auto before = firstBytes;
  IncrementalCache reopened(firstDirectory.path);
  const auto hit = reopened.lookup(cacheKey);
  expect(hit.hit(), "deterministic entry should round trip across instances");
  expect(reopened.store(cacheKey, *hit.entry).status ==
             IncrementalCacheStoreStatus::AlreadyPresent,
         "round-tripped entry should reuse the committed object");
  expect(readBytes(reopened.objectPath(cacheKey)) == before,
         "round trip must not change any cache object byte");
}

void testEverySingleInputInvalidates() {
  TemporaryDirectory directory;
  IncrementalCache cache(directory.path);
  const auto original = key();
  expect(cache.store(original, entry()).accepted(),
         "baseline object should be stored");

  auto incomplete = original;
  incomplete.trustFingerprint.clear();
  expect(cache.lookup(incomplete).status == IncrementalCacheLookupStatus::InvalidKey &&
             cache.store(incomplete, entry()).status == IncrementalCacheStoreStatus::InvalidKey,
         "a missing trust policy must prevent cache reads and writes");

  std::vector<IncrementalCacheKey> changed;
  changed.push_back(original);
  changed.back().sourceFingerprint = "sha256:source-v2";
  changed.push_back(original);
  changed.back().manifestFingerprint = "sha256:manifest-v2";
  changed.push_back(original);
  changed.back().targetTriple = "x86_64-unknown-zeno";
  changed.push_back(original);
  changed.back().profile = "freestanding";
  changed.push_back(original);
  changed.back().compilerIdentity = "zeno-stage0 0.2.0+other";
  changed.push_back(original);
  changed.back().abiFingerprint = "sha256:abi-v2";
  changed.push_back(original);
  changed.back().trustFingerprint = "sha256:trust-v2";
  changed.push_back(original);
  changed.back().lockFingerprint = "sha256:lock-v2";
  changed.push_back(original);
  changed.back().buildMode = "release";
  changed.push_back(original);
  changed.back().dependencies[0].fingerprint = "sha256:alloc-v2";

  for (const auto &candidate : changed) {
    const auto miss = cache.lookup(candidate);
    expect(miss.status == IncrementalCacheLookupStatus::Miss,
           "changing one structured input must invalidate the cache key");
    expect(miss.fingerprint != IncrementalCache::fingerprint(original),
           "an invalidated key must have a distinct content address");
  }
  expect(cache.lookup(original).hit(),
         "invalidated lookups must not evict the original object");
}

void testCorruptionDetectionAndRepair() {
  TemporaryDirectory directory;
  IncrementalCache cache(directory.path);
  const auto cacheKey = key();
  expect(cache.store(cacheKey, entry()).accepted(),
         "object should exist before corruption");
  const auto path = cache.objectPath(cacheKey);

  {
    std::fstream object(path, std::ios::in | std::ios::out | std::ios::binary);
    expect(static_cast<bool>(object), "cache object should be writable in test");
    object.seekp(24);
    char byte = 0;
    object.read(&byte, 1);
    object.seekp(24);
    byte ^= 0x5a;
    object.write(&byte, 1);
  }
  const auto corrupt = cache.lookup(cacheKey);
  expect(corrupt.status == IncrementalCacheLookupStatus::Miss,
         "checksum mismatch must fail closed as a cache miss");
  expect(!corrupt.entry.has_value(),
         "corrupt data must never be returned as a cache hit");
  expect(corrupt.message.find("checksum") != std::string::npos,
         "corrupt miss should retain its checksum failure reason");

  expect(cache.store(cacheKey, entry()).status ==
             IncrementalCacheStoreStatus::Stored,
         "storing over a corrupt object should atomically repair it");
  expect(cache.lookup(cacheKey).hit(), "repaired object should be readable");

  std::filesystem::resize_file(path, 10);
  const auto truncated = cache.lookup(cacheKey);
  expect(truncated.status == IncrementalCacheLookupStatus::Miss &&
             !truncated.entry.has_value(),
         "a truncated object must fail closed as a cache miss");
}

void testUnsupportedVersionIsMiss() {
  TemporaryDirectory directory;
  IncrementalCache cache(directory.path);
  const auto cacheKey = key();
  expect(cache.store(cacheKey, entry()).accepted(),
         "object should exist before version mutation");

  const auto path = cache.objectPath(cacheKey);
  {
    std::fstream object(path, std::ios::in | std::ios::out | std::ios::binary);
    expect(static_cast<bool>(object), "cache object version should be writable");
    object.seekp(8);
    const std::array<char, 4> unsupportedVersion{99, 0, 0, 0};
    object.write(unsupportedVersion.data(), unsupportedVersion.size());
  }

  const auto miss = cache.lookup(cacheKey);
  expect(miss.status == IncrementalCacheLookupStatus::Miss && !miss.hit() &&
             !miss.entry.has_value(),
         "an unsupported entry version must fail closed as a miss");
  expect(miss.message.find("version") != std::string::npos,
         "version miss should retain a useful reason");
  expect(cache.store(cacheKey, entry()).status ==
             IncrementalCacheStoreStatus::Stored,
         "a store should atomically replace an unsupported entry version");
  expect(cache.lookup(cacheKey).hit(),
         "replacement after version mismatch should be readable");
}

void testFullDiagnosticMetadataReplayOrder() {
  TemporaryDirectory directory;
  IncrementalCache cache(directory.path);
  const auto cacheKey = key();
  IncrementalCacheEntry original;
  original.interfaceSummary = "package=app";
  original.exitCode = 1;
  IncrementalCacheDiagnostic later;
  later.package = "b";
  later.file = "src/b.zn";
  later.offset = 10;
  later.length = 3;
  later.code = "E0201";
  later.severity = "error";
  later.stage = "sema";
  later.message = "later diagnostic";
  later.notes = {"second note"};
  later.category = "resolve";
  later.startLine = 4;
  later.startColumn = 2;
  later.endLine = 4;
  later.endColumn = 5;
  later.help = {"help later"};
  later.isStaged = false;
  IncrementalCacheDiagnostic first;
  first.package = "a";
  first.file = "src/a.zn";
  first.offset = 4;
  first.length = 1;
  first.code = "E0102";
  first.severity = "error";
  first.stage = "resolve";
  first.message = "first diagnostic";
  first.category = "resolve";
  first.startLine = 1;
  first.startColumn = 3;
  first.endLine = 1;
  first.endColumn = 4;
  first.isStaged = true;
  first.feature = "diagnostic-order";
  IncrementalCacheDiagnosticLabel label;
  label.file = "src/a.zn";
  label.offset = 0;
  label.length = 2;
  label.startLine = 1;
  label.startColumn = 1;
  label.endLine = 1;
  label.endColumn = 3;
  label.message = "label note";
  first.labels.push_back(label);
  IncrementalCacheDiagnostic sameOffsetEarlierCode;
  sameOffsetEarlierCode.package = "a";
  sameOffsetEarlierCode.file = "src/a.zn";
  sameOffsetEarlierCode.offset = 4;
  sameOffsetEarlierCode.length = 1;
  sameOffsetEarlierCode.code = "E0101";
  sameOffsetEarlierCode.severity = "error";
  sameOffsetEarlierCode.stage = "resolve";
  sameOffsetEarlierCode.message = "code ordering";
  original.diagnostics = {later, first, sameOffsetEarlierCode};

  const auto stored = cache.store(cacheKey, original);
  expect(stored.accepted(), "metadata rich entry should store");
  const auto hit = cache.lookup(cacheKey);
  expect(hit.hit() && hit.entry.has_value(),
         "metadata rich entry should hit after reopen");
  expect(hit.entry->exitCode == 1, "entry exit code should round trip");
  expect(hit.entry->diagnostics.size() == 3,
         "all diagnostics should round trip");
  expect(hit.entry->diagnostics[0].file == "src/a.zn" &&
             hit.entry->diagnostics[0].offset == 4 &&
             hit.entry->diagnostics[0].code == "E0101" &&
             hit.entry->diagnostics[1].code == "E0102" &&
             hit.entry->diagnostics[2].file == "src/b.zn",
         "diagnostics should replay in package/file/offset/code order");
  expect(hit.entry->diagnostics[1].category == "resolve" &&
             hit.entry->diagnostics[1].startLine == 1 &&
             hit.entry->diagnostics[1].startColumn == 3 &&
             hit.entry->diagnostics[1].endColumn == 4 &&
             hit.entry->diagnostics[1].isStaged &&
             hit.entry->diagnostics[1].feature == "diagnostic-order" &&
             hit.entry->diagnostics[1].labels.size() == 1 &&
             hit.entry->diagnostics[1].labels[0].message == "label note",
         "full diagnostic metadata should round trip exactly");

  auto missingTrust = cacheKey;
  missingTrust.trustFingerprint.clear();
  const auto invalidLookup = cache.lookup(missingTrust);
  expect(invalidLookup.status == IncrementalCacheLookupStatus::InvalidKey,
         "missing trustFingerprint must return InvalidKey");
  expect(invalidLookup.message.find("trust") != std::string::npos,
         "missing trust rejection should mention trust");
  expect(invalidLookup.fingerprint.empty(),
         "invalid key should not produce a content address");
  expect(cache.store(missingTrust, original).status ==
             IncrementalCacheStoreStatus::InvalidKey,
         "missing trustFingerprint must reject cache stores");

  expect(incrementalCacheContentFingerprint("abc") ==
             incrementalCacheContentFingerprint("abc") &&
             incrementalCacheContentFingerprint("abc") !=
                 incrementalCacheContentFingerprint("abd"),
         "content fingerprints should be deterministic and content sensitive");
}

void testConcurrentProcessWriters() {
  TemporaryDirectory directory;
  const auto cacheKey = key();
  constexpr int processCount = 8;
  std::vector<pid_t> children;
  children.reserve(processCount);
  for (int index = 0; index < processCount; ++index) {
    const pid_t child = ::fork();
    expect(child >= 0, "fork should succeed for concurrency test");
    if (child == 0) {
      IncrementalCache cache(directory.path);
      const auto stored = cache.store(cacheKey, entry());
      ::_exit(stored.accepted() ? 0 : 1);
    }
    children.push_back(child);
  }
  for (const auto child : children) {
    int status = 0;
    expect(::waitpid(child, &status, 0) == child,
           "concurrent writer should be reaped");
    expect(WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "every concurrent writer should observe a committed object");
  }

  IncrementalCache reopened(directory.path);
  const auto hit = reopened.lookup(cacheKey);
  expect(hit.hit() && *hit.entry == [&] {
           auto expected = entry();
           std::stable_sort(expected.diagnostics.begin(),
                            expected.diagnostics.end(),
                            [](const auto &left, const auto &right) {
                              return left.file < right.file;
                            });
           return expected;
         }(),
         "concurrent writers must leave one complete deterministic object");

  const auto objectName = reopened.objectPath(cacheKey).filename().string();
  for (const auto &item :
       std::filesystem::directory_iterator(reopened.objectPath(cacheKey).parent_path())) {
    expect(item.path().filename() == objectName,
           "atomic writers must not leave temporary files behind");
  }
}

} // namespace

int main() {
  try {
    testPersistentReopenAndDiagnosticReplay();
    testDeterministicEntryBytesAndDiagnosticOrder();
    testEverySingleInputInvalidates();
    testCorruptionDetectionAndRepair();
    testUnsupportedVersionIsMiss();
    testFullDiagnosticMetadataReplayOrder();
    testConcurrentProcessWriters();
    std::cout << "incremental_cache_test: PASS\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "incremental_cache_test: FAIL: " << error.what() << '\n';
    return 1;
  }
}
