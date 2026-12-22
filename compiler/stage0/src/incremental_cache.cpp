#include "incremental_cache.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <system_error>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace zeno::stage0 {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::array<std::uint8_t, 8> kMagic{'Z', 'E', 'N', 'O', 'I', 'C',
                                             '0', '1'};
constexpr std::uint32_t kKeyFormatVersion = 2;
constexpr std::uint32_t kEntryFormatVersion = 4;
constexpr std::uint64_t kMaximumObjectSize = 1024ULL * 1024ULL * 1024ULL;

class Sha256 {
public:
  void update(std::span<const std::uint8_t> input) {
    for (const auto byte : input) {
      block_[blockSize_++] = byte;
      if (blockSize_ == block_.size()) {
        transform();
        bitCount_ += 512;
        blockSize_ = 0;
      }
    }
  }

  std::array<std::uint8_t, 32> finish() {
    bitCount_ += static_cast<std::uint64_t>(blockSize_) * 8;
    block_[blockSize_++] = 0x80;
    if (blockSize_ > 56) {
      std::fill(block_.begin() + static_cast<std::ptrdiff_t>(blockSize_),
                block_.end(), 0);
      transform();
      blockSize_ = 0;
    }
    std::fill(block_.begin() + static_cast<std::ptrdiff_t>(blockSize_),
              block_.begin() + 56, 0);
    for (std::size_t index = 0; index < 8; ++index)
      block_[63 - index] =
          static_cast<std::uint8_t>(bitCount_ >> (index * 8));
    transform();

    std::array<std::uint8_t, 32> digest{};
    for (std::size_t word = 0; word < state_.size(); ++word) {
      for (std::size_t byte = 0; byte < 4; ++byte)
        digest[word * 4 + byte] = static_cast<std::uint8_t>(
            state_[word] >> ((3 - byte) * 8));
    }
    return digest;
  }

private:
  static constexpr std::array<std::uint32_t, 64> kRoundConstants{
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b,
      0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
      0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7,
      0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
      0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152,
      0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
      0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
      0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
      0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
      0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
      0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
      0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
      0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

  static std::uint32_t rotateRight(std::uint32_t value, unsigned count) {
    return (value >> count) | (value << (32 - count));
  }

  void transform() {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t index = 0; index < 16; ++index) {
      const auto offset = index * 4;
      words[index] = (static_cast<std::uint32_t>(block_[offset]) << 24) |
                     (static_cast<std::uint32_t>(block_[offset + 1]) << 16) |
                     (static_cast<std::uint32_t>(block_[offset + 2]) << 8) |
                     static_cast<std::uint32_t>(block_[offset + 3]);
    }
    for (std::size_t index = 16; index < words.size(); ++index) {
      const auto s0 = rotateRight(words[index - 15], 7) ^
                      rotateRight(words[index - 15], 18) ^
                      (words[index - 15] >> 3);
      const auto s1 = rotateRight(words[index - 2], 17) ^
                      rotateRight(words[index - 2], 19) ^
                      (words[index - 2] >> 10);
      words[index] = words[index - 16] + s0 + words[index - 7] + s1;
    }

    auto a = state_[0];
    auto b = state_[1];
    auto c = state_[2];
    auto d = state_[3];
    auto e = state_[4];
    auto f = state_[5];
    auto g = state_[6];
    auto h = state_[7];
    for (std::size_t index = 0; index < words.size(); ++index) {
      const auto sum1 = rotateRight(e, 6) ^ rotateRight(e, 11) ^
                        rotateRight(e, 25);
      const auto choice = (e & f) ^ (~e & g);
      const auto first = h + sum1 + choice + kRoundConstants[index] +
                         words[index];
      const auto sum0 = rotateRight(a, 2) ^ rotateRight(a, 13) ^
                        rotateRight(a, 22);
      const auto majority = (a & b) ^ (a & c) ^ (b & c);
      const auto second = sum0 + majority;
      h = g;
      g = f;
      f = e;
      e = d + first;
      d = c;
      c = b;
      b = a;
      a = first + second;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  std::array<std::uint32_t, 8> state_{0x6a09e667, 0xbb67ae85,
                                      0x3c6ef372, 0xa54ff53a,
                                      0x510e527f, 0x9b05688c,
                                      0x1f83d9ab, 0x5be0cd19};
  std::array<std::uint8_t, 64> block_{};
  std::uint64_t bitCount_ = 0;
  std::size_t blockSize_ = 0;
};

std::array<std::uint8_t, 32> sha256(std::span<const std::uint8_t> bytes) {
  Sha256 hash;
  hash.update(bytes);
  return hash.finish();
}

std::string hex(std::span<const std::uint8_t> bytes) {
  constexpr char digits[] = "0123456789abcdef";
  std::string output;
  output.reserve(bytes.size() * 2);
  for (const auto byte : bytes) {
    output.push_back(digits[byte >> 4]);
    output.push_back(digits[byte & 0x0f]);
  }
  return output;
}

void appendU32(Bytes &output, std::uint32_t value) {
  for (unsigned index = 0; index < 4; ++index)
    output.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
}

void appendU64(Bytes &output, std::uint64_t value) {
  for (unsigned index = 0; index < 8; ++index)
    output.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
}

void appendBytes(Bytes &output, std::span<const std::uint8_t> value) {
  appendU64(output, value.size());
  output.insert(output.end(), value.begin(), value.end());
}

void appendString(Bytes &output, std::string_view value) {
  appendBytes(output, {reinterpret_cast<const std::uint8_t *>(value.data()),
                       value.size()});
}

std::vector<IncrementalCacheDependency>
sortedDependencies(const IncrementalCacheKey &key) {
  auto dependencies = key.dependencies;
  std::sort(dependencies.begin(), dependencies.end(),
            [](const auto &left, const auto &right) {
              return left.identity < right.identity ||
                     (left.identity == right.identity &&
                      left.fingerprint < right.fingerprint);
            });
  return dependencies;
}

bool validateKey(const IncrementalCacheKey &key, std::string &message) {
  const std::array<std::pair<std::string_view, const std::string *>, 9> fields{{
      {"source fingerprint", &key.sourceFingerprint},
      {"manifest fingerprint", &key.manifestFingerprint},
      {"target triple", &key.targetTriple},
      {"profile", &key.profile},
      {"compiler identity", &key.compilerIdentity},
      {"ABI fingerprint", &key.abiFingerprint},
      {"trust fingerprint", &key.trustFingerprint},
      {"lock fingerprint", &key.lockFingerprint},
      {"build mode", &key.buildMode},
  }};
  for (const auto &[name, value] : fields) {
    if (value->empty()) {
      message = std::string(name) + " is empty";
      return false;
    }
  }
  auto dependencies = sortedDependencies(key);
  for (std::size_t index = 0; index < dependencies.size(); ++index) {
    if (dependencies[index].identity.empty() ||
        dependencies[index].fingerprint.empty()) {
      message = "dependency identity and fingerprint must be non-empty";
      return false;
    }
    if (index != 0 &&
        dependencies[index - 1].identity == dependencies[index].identity) {
      message = "duplicate dependency identity: " + dependencies[index].identity;
      return false;
    }
  }
  return true;
}

Bytes canonicalKey(const IncrementalCacheKey &key) {
  Bytes output;
  appendString(output, "zeno.incremental-cache-key");
  appendU32(output, kKeyFormatVersion);
  appendString(output, "source");
  appendString(output, key.sourceFingerprint);
  appendString(output, "manifest");
  appendString(output, key.manifestFingerprint);
  appendString(output, "target");
  appendString(output, key.targetTriple);
  appendString(output, "profile");
  appendString(output, key.profile);
  appendString(output, "compiler");
  appendString(output, key.compilerIdentity);
  appendString(output, "abi");
  appendString(output, key.abiFingerprint);
  appendString(output, "trust");
  appendString(output, key.trustFingerprint);
  appendString(output, "lock");
  appendString(output, key.lockFingerprint);
  appendString(output, "mode");
  appendString(output, key.buildMode);
  const auto dependencies = sortedDependencies(key);
  appendU64(output, dependencies.size());
  for (const auto &dependency : dependencies) {
    appendString(output, dependency.identity);
    appendString(output, dependency.fingerprint);
  }
  return output;
}

void canonicalizeDiagnostics(IncrementalCacheEntry &entry) {
  std::stable_sort(entry.diagnostics.begin(), entry.diagnostics.end(),
                   [](const auto &left, const auto &right) {
                     return std::tie(left.package, left.file, left.offset,
                                     left.code, left.message, left.length,
                                     left.severity, left.stage, left.category,
                                     left.startLine, left.startColumn,
                                     left.endLine, left.endColumn, left.notes,
                                     left.help, left.isStaged, left.feature) <
                            std::tie(right.package, right.file, right.offset,
                                     right.code, right.message, right.length,
                                     right.severity, right.stage,
                                     right.category, right.startLine,
                                     right.startColumn, right.endLine,
                                     right.endColumn, right.notes, right.help,
                                     right.isStaged, right.feature);
                   });
}

Bytes encodeObject(const Bytes &key, const IncrementalCacheEntry &entry) {
  Bytes output(kMagic.begin(), kMagic.end());
  appendU32(output, kEntryFormatVersion);
  appendBytes(output, key);
  appendString(output, entry.interfaceSummary);
  appendBytes(output, entry.artifact);
  appendU64(output, entry.diagnostics.size());
  for (const auto &diagnostic : entry.diagnostics) {
    appendString(output, diagnostic.package);
    appendString(output, diagnostic.file);
    appendU64(output, diagnostic.offset);
    appendU64(output, diagnostic.length);
    appendString(output, diagnostic.code);
    appendString(output, diagnostic.severity);
    appendString(output, diagnostic.stage);
    appendString(output, diagnostic.message);
    appendU64(output, diagnostic.notes.size());
    for (const auto &note : diagnostic.notes)
      appendString(output, note);
    appendString(output, diagnostic.category);
    appendU64(output, diagnostic.startLine);
    appendU64(output, diagnostic.startColumn);
    appendU64(output, diagnostic.endLine);
    appendU64(output, diagnostic.endColumn);
    appendU64(output, diagnostic.labels.size());
    for (const auto &label : diagnostic.labels) {
      appendString(output, label.file);
      appendU64(output, label.offset);
      appendU64(output, label.length);
      appendU64(output, label.startLine);
      appendU64(output, label.startColumn);
      appendU64(output, label.endLine);
      appendU64(output, label.endColumn);
      appendString(output, label.message);
    }
    appendU64(output, diagnostic.help.size());
    for (const auto &help : diagnostic.help)
      appendString(output, help);
    appendU32(output, diagnostic.isStaged ? 1U : 0U);
    appendString(output, diagnostic.feature);
  }
  appendU32(output, static_cast<std::uint32_t>(entry.exitCode));
  const auto checksum = sha256(output);
  output.insert(output.end(), checksum.begin(), checksum.end());
  return output;
}

class Decoder {
public:
  explicit Decoder(std::span<const std::uint8_t> input) : input_(input) {}

  bool u32(std::uint32_t &value) {
    if (!has(4))
      return false;
    value = 0;
    for (unsigned index = 0; index < 4; ++index)
      value |= static_cast<std::uint32_t>(input_[position_++]) << (index * 8);
    return true;
  }

  bool u64(std::uint64_t &value) {
    if (!has(8))
      return false;
    value = 0;
    for (unsigned index = 0; index < 8; ++index)
      value |= static_cast<std::uint64_t>(input_[position_++]) << (index * 8);
    return true;
  }

  bool bytes(Bytes &value) {
    std::uint64_t size = 0;
    if (!u64(size) || size > remaining())
      return false;
    value.assign(input_.begin() + static_cast<std::ptrdiff_t>(position_),
                 input_.begin() + static_cast<std::ptrdiff_t>(position_ + size));
    position_ += static_cast<std::size_t>(size);
    return true;
  }

  bool string(std::string &value) {
    Bytes bytesValue;
    if (!bytes(bytesValue))
      return false;
    value.assign(reinterpret_cast<const char *>(bytesValue.data()),
                 bytesValue.size());
    return true;
  }

  [[nodiscard]] std::size_t remaining() const {
    return input_.size() - position_;
  }

private:
  [[nodiscard]] bool has(std::size_t size) const {
    return size <= remaining();
  }

  std::span<const std::uint8_t> input_;
  std::size_t position_ = 0;
};

enum class DecodeStatus { Valid, Corrupt, UnsupportedVersion };

DecodeStatus decodeObject(std::span<const std::uint8_t> object,
                          const Bytes &expectedKey,
                          IncrementalCacheEntry &entry,
                          std::string &message) {
  if (object.size() < kMagic.size() + 4 + 32) {
    message = "cache object is truncated";
    return DecodeStatus::Corrupt;
  }
  if (!std::equal(kMagic.begin(), kMagic.end(), object.begin())) {
    message = "cache object magic does not match";
    return DecodeStatus::Corrupt;
  }

  Decoder header(object.subspan(kMagic.size(), 4));
  std::uint32_t version = 0;
  if (!header.u32(version)) {
    message = "cache object version is truncated";
    return DecodeStatus::Corrupt;
  }
  if (version != kEntryFormatVersion) {
    message = "cache object version is unsupported";
    return DecodeStatus::UnsupportedVersion;
  }
  const auto content = object.first(object.size() - 32);
  const auto expectedChecksum = sha256(content);
  if (!std::equal(expectedChecksum.begin(), expectedChecksum.end(),
                  object.end() - 32)) {
    message = "cache object checksum does not match";
    return DecodeStatus::Corrupt;
  }

  Decoder decoder(content.subspan(kMagic.size()));
  Bytes storedKey;
  std::uint32_t decodedVersion = 0;
  if (!decoder.u32(decodedVersion) || decodedVersion != version) {
    message = "cache object version is invalid";
    return DecodeStatus::Corrupt;
  }
  if (!decoder.bytes(storedKey) || storedKey != expectedKey) {
    message = "cache object key does not match its address";
    return DecodeStatus::Corrupt;
  }
  if (!decoder.string(entry.interfaceSummary)) {
    message = "cache interface summary is truncated";
    return DecodeStatus::Corrupt;
  }
  if (!decoder.bytes(entry.artifact)) {
    message = "cache artifact is truncated";
    return DecodeStatus::Corrupt;
  }
  std::uint64_t diagnosticCount = 0;
  if (!decoder.u64(diagnosticCount) ||
      diagnosticCount > decoder.remaining() / 8) {
    message = "cache diagnostic count is invalid";
    return DecodeStatus::Corrupt;
  }
  entry.diagnostics.clear();
  entry.diagnostics.reserve(static_cast<std::size_t>(diagnosticCount));
  for (std::uint64_t index = 0; index < diagnosticCount; ++index) {
    IncrementalCacheDiagnostic diagnostic;
    std::uint64_t noteCount = 0;
    if (!decoder.string(diagnostic.package) ||
        !decoder.string(diagnostic.file) || !decoder.u64(diagnostic.offset) ||
        !decoder.u64(diagnostic.length) || !decoder.string(diagnostic.code) ||
        !decoder.string(diagnostic.severity) ||
        !decoder.string(diagnostic.stage) ||
        !decoder.string(diagnostic.message) || !decoder.u64(noteCount) ||
        noteCount > decoder.remaining() / 8) {
      message = "cache diagnostic is truncated";
      return DecodeStatus::Corrupt;
    }
    diagnostic.notes.reserve(static_cast<std::size_t>(noteCount));
    for (std::uint64_t note = 0; note < noteCount; ++note) {
      std::string text;
      if (!decoder.string(text)) {
        message = "cache diagnostic note is truncated";
        return DecodeStatus::Corrupt;
      }
      diagnostic.notes.push_back(std::move(text));
    }
    std::uint64_t labelCount = 0;
    if (!decoder.string(diagnostic.category) ||
        !decoder.u64(diagnostic.startLine) ||
        !decoder.u64(diagnostic.startColumn) ||
        !decoder.u64(diagnostic.endLine) ||
        !decoder.u64(diagnostic.endColumn) ||
        !decoder.u64(labelCount) || labelCount > decoder.remaining() / 8) {
      message = "cache diagnostic metadata is truncated";
      return DecodeStatus::Corrupt;
    }
    diagnostic.labels.reserve(static_cast<std::size_t>(labelCount));
    for (std::uint64_t labelIndex = 0; labelIndex < labelCount; ++labelIndex) {
      IncrementalCacheDiagnosticLabel label;
      if (!decoder.string(label.file) || !decoder.u64(label.offset) ||
          !decoder.u64(label.length) || !decoder.u64(label.startLine) ||
          !decoder.u64(label.startColumn) || !decoder.u64(label.endLine) ||
          !decoder.u64(label.endColumn) ||
          !decoder.string(label.message)) {
        message = "cache diagnostic label is truncated";
        return DecodeStatus::Corrupt;
      }
      diagnostic.labels.push_back(std::move(label));
    }
    std::uint64_t helpCount = 0;
    if (!decoder.u64(helpCount) || helpCount > decoder.remaining() / 8) {
      message = "cache diagnostic help count is invalid";
      return DecodeStatus::Corrupt;
    }
    diagnostic.help.reserve(static_cast<std::size_t>(helpCount));
    for (std::uint64_t helpIndex = 0; helpIndex < helpCount; ++helpIndex) {
      std::string text;
      if (!decoder.string(text)) {
        message = "cache diagnostic help is truncated";
        return DecodeStatus::Corrupt;
      }
      diagnostic.help.push_back(std::move(text));
    }
    std::uint32_t staged = 0;
    if (!decoder.u32(staged) || staged > 1 ||
        !decoder.string(diagnostic.feature)) {
      message = "cache diagnostic flags are truncated";
      return DecodeStatus::Corrupt;
    }
    diagnostic.isStaged = staged != 0;
    entry.diagnostics.push_back(std::move(diagnostic));
  }
  std::uint32_t exitCode = 0;
  if (!decoder.u32(exitCode)) {
    message = "cache entry exit code is truncated";
    return DecodeStatus::Corrupt;
  }
  entry.exitCode = static_cast<std::int32_t>(exitCode);
  if (decoder.remaining() != 0) {
    message = "cache object contains trailing data";
    return DecodeStatus::Corrupt;
  }
  return DecodeStatus::Valid;
}

std::shared_ptr<std::mutex> mutexFor(const std::filesystem::path &path) {
  static std::mutex registryMutex;
  static std::map<std::string, std::weak_ptr<std::mutex>> registry;
  const auto name = path.lexically_normal().string();
  std::lock_guard guard(registryMutex);
  auto &slot = registry[name];
  auto mutex = slot.lock();
  if (!mutex) {
    mutex = std::make_shared<std::mutex>();
    slot = mutex;
  }
  return mutex;
}

class CacheLock {
public:
  CacheLock(const std::filesystem::path &path, bool exclusive,
            std::string &message)
      : mutex_(mutexFor(path)), localLock_(*mutex_) {
    descriptor_ = ::open(path.c_str(), O_CREAT | O_RDWR, 0600);
    if (descriptor_ < 0) {
      message = "cannot open cache lock: " +
                std::error_code(errno, std::generic_category()).message();
      return;
    }
    const int operation = exclusive ? LOCK_EX : LOCK_SH;
    while (::flock(descriptor_, operation) != 0) {
      if (errno == EINTR)
        continue;
      message = "cannot acquire cache lock: " +
                std::error_code(errno, std::generic_category()).message();
      ::close(descriptor_);
      descriptor_ = -1;
      return;
    }
  }

  CacheLock(const CacheLock &) = delete;
  CacheLock &operator=(const CacheLock &) = delete;

  ~CacheLock() {
    if (descriptor_ >= 0) {
      ::flock(descriptor_, LOCK_UN);
      ::close(descriptor_);
    }
  }

  [[nodiscard]] bool acquired() const { return descriptor_ >= 0; }

private:
  std::shared_ptr<std::mutex> mutex_;
  std::unique_lock<std::mutex> localLock_;
  int descriptor_ = -1;
};

bool ensureDirectory(const std::filesystem::path &path, std::string &message) {
  std::error_code error;
  std::filesystem::create_directories(path, error);
  if (error) {
    message = "cannot create cache directory " + path.string() + ": " +
              error.message();
    return false;
  }
  return true;
}

enum class ReadStatus { Found, Missing, Error };

ReadStatus readFile(const std::filesystem::path &path, Bytes &bytes,
                    std::string &message) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (error) {
    if (error == std::errc::no_such_file_or_directory)
      return ReadStatus::Missing;
    message = "cannot stat cache object: " + error.message();
    return ReadStatus::Error;
  }
  if (size > kMaximumObjectSize) {
    message = "cache object exceeds the size limit";
    return ReadStatus::Error;
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    message = "cannot open cache object for reading";
    return ReadStatus::Error;
  }
  bytes.resize(static_cast<std::size_t>(size));
  if (size != 0)
    input.read(reinterpret_cast<char *>(bytes.data()),
               static_cast<std::streamsize>(size));
  if (!input || input.peek() != std::ifstream::traits_type::eof()) {
    message = "cannot read complete cache object";
    return ReadStatus::Error;
  }
  return ReadStatus::Found;
}

bool writeAll(int descriptor, std::span<const std::uint8_t> bytes,
              std::string &message) {
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const auto remaining = bytes.size() - offset;
    const auto amount = ::write(descriptor, bytes.data() + offset, remaining);
    if (amount < 0 && errno == EINTR)
      continue;
    if (amount <= 0) {
      message = "cannot write cache object: " +
                std::error_code(errno, std::generic_category()).message();
      return false;
    }
    offset += static_cast<std::size_t>(amount);
  }
  return true;
}

bool atomicWrite(const std::filesystem::path &path,
                 std::span<const std::uint8_t> bytes, std::string &message) {
  static std::atomic<std::uint64_t> sequence{0};
  std::filesystem::path temporary;
  int descriptor = -1;
  for (unsigned attempt = 0; attempt < 32; ++attempt) {
    temporary = path.string() + ".tmp." + std::to_string(::getpid()) + "." +
                std::to_string(sequence.fetch_add(1));
    descriptor = ::open(temporary.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (descriptor >= 0)
      break;
    if (errno != EEXIST) {
      message = "cannot create cache temporary file: " +
                std::error_code(errno, std::generic_category()).message();
      return false;
    }
  }
  if (descriptor < 0) {
    message = "cannot allocate a unique cache temporary file";
    return false;
  }

  bool success = writeAll(descriptor, bytes, message);
  if (success && ::fsync(descriptor) != 0) {
    message = "cannot sync cache temporary file: " +
              std::error_code(errno, std::generic_category()).message();
    success = false;
  }
  if (::close(descriptor) != 0 && success) {
    message = "cannot close cache temporary file: " +
              std::error_code(errno, std::generic_category()).message();
    success = false;
  }
  if (success && ::rename(temporary.c_str(), path.c_str()) != 0) {
    message = "cannot commit cache object: " +
              std::error_code(errno, std::generic_category()).message();
    success = false;
  }
  if (!success) {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    return false;
  }

  const int directory = ::open(path.parent_path().c_str(), O_RDONLY);
  if (directory >= 0) {
    ::fsync(directory);
    ::close(directory);
  }
  return true;
}

std::string rawFingerprint(const IncrementalCacheKey &key) {
  const auto encoded = canonicalKey(key);
  return hex(sha256(encoded));
}

std::filesystem::path objectPathFor(const std::filesystem::path &root,
                                    std::string_view digest) {
  return root / "v1" / "objects" / std::string(digest.substr(0, 2)) /
         (std::string(digest.substr(2)) + ".zic");
}

std::filesystem::path lockPathFor(const std::filesystem::path &root,
                                  std::string_view digest) {
  return root / "v1" / "locks" / (std::string(digest) + ".lock");
}

} // namespace

std::string incrementalCacheContentFingerprint(std::string_view content) {
  return "sha256:" +
         hex(sha256({reinterpret_cast<const std::uint8_t *>(content.data()),
                     content.size()}));
}

IncrementalCache::IncrementalCache(std::filesystem::path root)
    : root_(std::move(root)) {}

std::string IncrementalCache::fingerprint(const IncrementalCacheKey &key) {
  return "sha256:" + rawFingerprint(key);
}

std::filesystem::path
IncrementalCache::objectPath(const IncrementalCacheKey &key) const {
  return objectPathFor(root_, rawFingerprint(key));
}

IncrementalCacheLookup
IncrementalCache::lookup(const IncrementalCacheKey &key) const {
  IncrementalCacheLookup result;
  std::string validationMessage;
  if (!validateKey(key, validationMessage)) {
    result.status = IncrementalCacheLookupStatus::InvalidKey;
    result.message = std::move(validationMessage);
    return result;
  }

  const auto encodedKey = canonicalKey(key);
  const auto digest = hex(sha256(encodedKey));
  result.fingerprint = "sha256:" + digest;
  const auto lockPath = lockPathFor(root_, digest);
  if (!ensureDirectory(lockPath.parent_path(), result.message)) {
    result.status = IncrementalCacheLookupStatus::IoError;
    return result;
  }
  CacheLock lock(lockPath, false, result.message);
  if (!lock.acquired()) {
    result.status = IncrementalCacheLookupStatus::IoError;
    return result;
  }

  Bytes object;
  const auto read = readFile(objectPathFor(root_, digest), object, result.message);
  if (read == ReadStatus::Missing) {
    result.status = IncrementalCacheLookupStatus::Miss;
    return result;
  }
  if (read == ReadStatus::Error) {
    result.status = IncrementalCacheLookupStatus::IoError;
    return result;
  }
  IncrementalCacheEntry entry;
  const auto decoded = decodeObject(object, encodedKey, entry, result.message);
  if (decoded == DecodeStatus::UnsupportedVersion) {
    result.status = IncrementalCacheLookupStatus::Miss;
    return result;
  }
  if (decoded != DecodeStatus::Valid) {
    result.status = IncrementalCacheLookupStatus::Miss;
    return result;
  }
  result.status = IncrementalCacheLookupStatus::Hit;
  result.entry = std::move(entry);
  return result;
}

IncrementalCacheStoreResult
IncrementalCache::store(const IncrementalCacheKey &key,
                        IncrementalCacheEntry entry) const {
  IncrementalCacheStoreResult result;
  if (!validateKey(key, result.message)) {
    result.status = IncrementalCacheStoreStatus::InvalidKey;
    return result;
  }
  canonicalizeDiagnostics(entry);
  const auto encodedKey = canonicalKey(key);
  const auto digest = hex(sha256(encodedKey));
  result.fingerprint = "sha256:" + digest;
  const auto path = objectPathFor(root_, digest);
  const auto lockPath = lockPathFor(root_, digest);
  if (!ensureDirectory(path.parent_path(), result.message) ||
      !ensureDirectory(lockPath.parent_path(), result.message)) {
    result.status = IncrementalCacheStoreStatus::IoError;
    return result;
  }
  CacheLock lock(lockPath, true, result.message);
  if (!lock.acquired()) {
    result.status = IncrementalCacheStoreStatus::IoError;
    return result;
  }

  Bytes existing;
  std::string readMessage;
  const auto read = readFile(path, existing, readMessage);
  if (read == ReadStatus::Found) {
    IncrementalCacheEntry decoded;
    std::string decodeMessage;
    if (decodeObject(existing, encodedKey, decoded, decodeMessage) ==
        DecodeStatus::Valid) {
      result.status = IncrementalCacheStoreStatus::AlreadyPresent;
      return result;
    }
  } else if (read == ReadStatus::Error) {
    result.status = IncrementalCacheStoreStatus::IoError;
    result.message = std::move(readMessage);
    return result;
  }

  const auto object = encodeObject(encodedKey, entry);
  if (!atomicWrite(path, object, result.message)) {
    result.status = IncrementalCacheStoreStatus::IoError;
    return result;
  }
  result.status = IncrementalCacheStoreStatus::Stored;
  return result;
}

bool IncrementalCache::erase(const IncrementalCacheKey &key,
                             std::string *error) const {
  std::string message;
  if (!validateKey(key, message)) {
    if (error)
      *error = std::move(message);
    return false;
  }
  const auto digest = rawFingerprint(key);
  const auto lockPath = lockPathFor(root_, digest);
  if (!ensureDirectory(lockPath.parent_path(), message)) {
    if (error)
      *error = std::move(message);
    return false;
  }
  CacheLock lock(lockPath, true, message);
  if (!lock.acquired()) {
    if (error)
      *error = std::move(message);
    return false;
  }
  std::error_code removeError;
  const bool removed = std::filesystem::remove(objectPathFor(root_, digest),
                                                removeError);
  if (removeError) {
    if (error)
      *error = "cannot erase cache object: " + removeError.message();
    return false;
  }
  return removed;
}

} // namespace zeno::stage0
