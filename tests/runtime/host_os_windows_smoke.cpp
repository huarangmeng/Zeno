#include "host_os.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace {

static_assert(sizeof(STARTUPINFOW) == 104);
static_assert(sizeof(STARTUPINFOEXW) == 112);
static_assert(offsetof(STARTUPINFOEXW, lpAttributeList) == 104);
static_assert(sizeof(PROCESS_INFORMATION) == 24);
static_assert(offsetof(PROCESS_INFORMATION, dwProcessId) == 16);

void testConcurrentArgumentLookup() {
  std::thread readers[16];
  for (auto &reader : readers) {
    reader = std::thread([] {
      zeno_runtime_bytes argument{};
      assert(zeno_runtime_env_argv_at(0, &argument) == ZENO_RUNTIME_HOST_OK);
      assert(argument.data != nullptr && argument.length != 0);
      assert(zeno_runtime_env_argc() != 0);
    });
  }
  for (auto &reader : readers) reader.join();
}

zeno_runtime_bytes byteView(std::string_view text) noexcept {
  return zeno_runtime_bytes{
      reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

std::string textOf(const zeno_runtime_host_buffer &buffer) {
  if (buffer.data == nullptr || buffer.length == 0) {
    return std::string();
  }
  return std::string(reinterpret_cast<const char *>(buffer.data),
                     buffer.length);
}

bool contains(const std::string &text, const std::string &needle) {
  return text.find(needle) != std::string::npos;
}

std::string joinPath(const std::string &base, const std::string &name) {
  if (base.empty() || base.back() == '/' || base.back() == '\\') {
    return base + name;
  }
  return base + "/" + name;
}

std::string tempRoot() {
  zeno_runtime_host_buffer value{};
  int32_t found = 0;
  assert(zeno_runtime_env_get_var(byteView("TEMP"), &value, &found) ==
         ZENO_RUNTIME_HOST_OK);
  if (found == 0) {
    assert(zeno_runtime_env_get_var(byteView("TMP"), &value, &found) ==
           ZENO_RUNTIME_HOST_OK);
  }
  if (found == 0) {
    return "C:/Windows/Temp";
  }
  std::string base = textOf(value);
  zeno_runtime_host_buffer_free(&value);
  return base;
}

void testStandardInput() {
  HANDLE readEnd = nullptr;
  HANDLE writeEnd = nullptr;
  assert(::CreatePipe(&readEnd, &writeEnd, nullptr, 0));
  DWORD written = 0;
  assert(::WriteFile(writeEnd, "abc", 3, &written, nullptr));
  assert(written == 3);
  assert(::CloseHandle(writeEnd));
  const HANDLE saved = ::GetStdHandle(STD_INPUT_HANDLE);
  assert(::SetStdHandle(STD_INPUT_HANDLE, readEnd));
  uint8_t bytes[4];
  size_t count = 0;
  assert(zeno_runtime_io_read_stdin(bytes, sizeof(bytes), &count) ==
         ZENO_RUNTIME_HOST_OK);
  assert(count == 3 && std::memcmp(bytes, "abc", 3) == 0);
  assert(zeno_runtime_io_read_stdin(bytes, sizeof(bytes), &count) ==
         ZENO_RUNTIME_HOST_OK);
  assert(count == 0);
  assert(::SetStdHandle(STD_INPUT_HANDLE, saved));
  assert(::CloseHandle(readEnd));
}

void testMissingStandardStreams() {
  const HANDLE savedIn = ::GetStdHandle(STD_INPUT_HANDLE);
  const HANDLE savedOut = ::GetStdHandle(STD_OUTPUT_HANDLE);
  const HANDLE savedErr = ::GetStdHandle(STD_ERROR_HANDLE);
  assert(::SetStdHandle(STD_INPUT_HANDLE, nullptr));
  assert(::SetStdHandle(STD_OUTPUT_HANDLE, nullptr));
  assert(::SetStdHandle(STD_ERROR_HANDLE, nullptr));
  uint8_t byte = 0;
  size_t count = 42;
  assert(zeno_runtime_io_read_stdin(&byte, 1, &count) ==
         ZENO_RUNTIME_HOST_CLOSED);
  assert(count == 0);
  count = 42;
  assert(zeno_runtime_io_write_stdout(byteView("out"), &count) ==
         ZENO_RUNTIME_HOST_CLOSED);
  assert(count == 0);
  count = 42;
  assert(zeno_runtime_io_write_stderr(byteView("err"), &count) ==
         ZENO_RUNTIME_HOST_CLOSED);
  assert(count == 0);
  assert(::SetStdHandle(STD_INPUT_HANDLE, savedIn));
  assert(::SetStdHandle(STD_OUTPUT_HANDLE, savedOut));
  assert(::SetStdHandle(STD_ERROR_HANDLE, savedErr));
}

void testFilesystem(const std::string &root) {
  assert(zeno_runtime_fs_create_dir_all(byteView(root)) == ZENO_RUNTIME_HOST_OK);
  const std::string nested = joinPath(root, "nested/dir");
  assert(zeno_runtime_fs_create_dir_all(byteView(nested)) ==
         ZENO_RUNTIME_HOST_OK);

  const std::string filePath = joinPath(nested, "data.txt");
  assert(zeno_runtime_fs_write_all(byteView(filePath), byteView("hello")) ==
         ZENO_RUNTIME_HOST_OK);
  zeno_runtime_host_buffer buffer{};
  assert(zeno_runtime_fs_read_all(byteView(filePath), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(buffer) == "hello");
  zeno_runtime_host_buffer_free(&buffer);
  assert(buffer.data == nullptr && buffer.length == 0);

  int32_t found = 0;
  assert(zeno_runtime_fs_exists(byteView(filePath), &found) ==
         ZENO_RUNTIME_HOST_OK);
  assert(found == 1);
  assert(zeno_runtime_fs_exists(byteView(joinPath(root, "missing")), &found) ==
         ZENO_RUNTIME_HOST_OK);
  assert(found == 0);

  zeno_runtime_file_metadata metadata{};
  assert(zeno_runtime_fs_metadata(byteView(filePath), &metadata) ==
         ZENO_RUNTIME_HOST_OK);
  assert(metadata.kind == ZENO_RUNTIME_FILE_KIND_FILE);
  assert(metadata.size == 5);

  const std::string renamedPath = joinPath(nested, "renamed.txt");
  assert(zeno_runtime_fs_rename(byteView(filePath), byteView(renamedPath)) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_write_atomic(byteView(renamedPath),
                                     byteView("version 2")) ==
         ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_fs_read_all(byteView(renamedPath), &buffer) ==
         ZENO_RUNTIME_HOST_OK);
  assert(textOf(buffer) == "version 2");
  zeno_runtime_host_buffer_free(&buffer);

  const std::string canonicalInput = joinPath(nested, "renamed.txt");
  zeno_runtime_host_buffer canonical{};
  assert(zeno_runtime_fs_canonicalize(byteView(canonicalInput), &canonical) ==
         ZENO_RUNTIME_HOST_OK);
  assert(canonical.data != nullptr && canonical.length > 0);
  zeno_runtime_host_buffer_free(&canonical);

  for (int index = 0; index < 6; ++index) {
    char name[32];
    assert(std::snprintf(name, sizeof(name), "entry-%02d.txt", index) > 0);
    assert(zeno_runtime_fs_write_all(byteView(joinPath(nested, name)),
                                    byteView("x")) == ZENO_RUNTIME_HOST_OK);
  }
  zeno_runtime_dir_list list{};
  assert(zeno_runtime_fs_read_dir(byteView(nested), &list) ==
         ZENO_RUNTIME_HOST_OK);
  assert(list.count == 7);
  for (size_t index = 0; index < list.count; ++index) {
    assert(list.entries[index].name.data != nullptr);
    assert(list.entries[index].path.data != nullptr);
  }
  zeno_runtime_fs_dir_list_free(&list);
  assert(list.entries == nullptr && list.count == 0);

  // Verbatim paths disable Win32's normal slash and duplicate-separator fixes.
  std::string verbatim = nested;
  for (char &ch : verbatim) {
    if (ch == '/') ch = '\\';
  }
  if (verbatim.size() >= 3 && verbatim[1] == ':' && verbatim[2] == '\\') {
    verbatim = "\\\\?\\" + verbatim;
    for (const std::string &base : {verbatim, verbatim + "\\"}) {
      assert(zeno_runtime_fs_read_dir(byteView(base), &list) ==
             ZENO_RUNTIME_HOST_OK);
      assert(list.count == 7);
      const std::string prefix = base.back() == '\\' ? base : base + "\\";
      for (size_t index = 0; index < list.count; ++index) {
        const auto &entry = list.entries[index];
        assert(textOf(entry.path) == prefix + textOf(entry.name));
      }
      zeno_runtime_fs_dir_list_free(&list);
    }
    const auto checkCanonicalRoundTrip = [](const std::string &path) {
      assert(zeno_runtime_fs_write_all(byteView(path), byteView("verbatim")) ==
             ZENO_RUNTIME_HOST_OK);
      zeno_runtime_host_buffer resolved{};
      assert(zeno_runtime_fs_canonicalize(byteView(path), &resolved) ==
             ZENO_RUNTIME_HOST_OK);
      const std::string resolvedPath = textOf(resolved);
      zeno_runtime_host_buffer_free(&resolved);
      assert(resolvedPath.rfind("\\\\?\\", 0) == 0);
      zeno_runtime_host_buffer contents{};
      assert(zeno_runtime_fs_read_all(byteView(resolvedPath), &contents) ==
             ZENO_RUNTIME_HOST_OK);
      assert(textOf(contents) == "verbatim");
      zeno_runtime_host_buffer_free(&contents);
      assert(zeno_runtime_fs_remove_file(byteView(path)) == ZENO_RUNTIME_HOST_OK);
    };
    checkCanonicalRoundTrip(verbatim + "\\literal.");
    std::string longDirectory = verbatim + "\\" + std::string(140, 'a') +
                                "\\" + std::string(140, 'b');
    assert(zeno_runtime_fs_create_dir_all(byteView(longDirectory)) ==
           ZENO_RUNTIME_HOST_OK);
    checkCanonicalRoundTrip(longDirectory + "\\value.txt");
    const std::string atomicLongName = longDirectory + "\\" + std::string(255, 'x');
    assert(zeno_runtime_fs_write_all(byteView(atomicLongName), byteView("old")) ==
           ZENO_RUNTIME_HOST_OK);
    assert(zeno_runtime_fs_write_atomic(byteView(atomicLongName), byteView("replacement")) ==
           ZENO_RUNTIME_HOST_OK);
    zeno_runtime_host_buffer replacement{};
    assert(zeno_runtime_fs_read_all(byteView(atomicLongName), &replacement) ==
           ZENO_RUNTIME_HOST_OK);
    assert(textOf(replacement) == "replacement");
    zeno_runtime_host_buffer_free(&replacement);
    assert(zeno_runtime_fs_remove_dir_all(byteView(longDirectory)) ==
           ZENO_RUNTIME_HOST_OK);
  }

  zeno_runtime_file *file = nullptr;
  assert(zeno_runtime_io_file_create(byteView(joinPath(root, "stream.txt")),
                                    &file) == ZENO_RUNTIME_HOST_OK);
  size_t written = 0;
  assert(zeno_runtime_io_file_write(file, byteView("streamed"), &written) ==
         ZENO_RUNTIME_HOST_OK);
  assert(written == 8);
  assert(zeno_runtime_io_file_flush(file) == ZENO_RUNTIME_HOST_OK);
  assert(zeno_runtime_io_file_close(file) == ZENO_RUNTIME_HOST_OK);
  file = nullptr;
  assert(zeno_runtime_io_file_open(byteView(joinPath(root, "stream.txt")),
                                  &file) == ZENO_RUNTIME_HOST_OK);
  uint8_t scratch[32]{};
  size_t readCount = 0;
  assert(zeno_runtime_io_file_read(file, scratch, sizeof(scratch), &readCount) ==
         ZENO_RUNTIME_HOST_OK);
  assert(readCount == 8);
  assert(std::memcmp(scratch, "streamed", 8) == 0);
  assert(zeno_runtime_io_file_close(file) == ZENO_RUNTIME_HOST_OK);
}

void testEnvironmentAndDirectory(const std::string &root) {
  assert(::SetEnvironmentVariableA("ZENO_WIN_HOST_SMOKE", "value-1") != 0);
  zeno_runtime_host_buffer value{};
  int32_t found = 0;
  assert(zeno_runtime_env_get_var(byteView("ZENO_WIN_HOST_SMOKE"), &value,
                                 &found) == ZENO_RUNTIME_HOST_OK);
  assert(found == 1);
  assert(textOf(value) == "value-1");
  zeno_runtime_host_buffer_free(&value);

  const wchar_t invalidUtf16[] = {0xd800, 0};
  assert(::SetEnvironmentVariableW(L"ZENO_WIN_HOST_SMOKE", invalidUtf16) != 0);
  assert(zeno_runtime_env_get_var(byteView("ZENO_WIN_HOST_SMOKE"), &value,
                                 &found) == ZENO_RUNTIME_HOST_INVALID_UTF8);
  assert(found == 0 && value.data == nullptr);

  assert(zeno_runtime_env_get_var(byteView("ZENO_WIN_HOST_SMOKE_MISSING"),
                                 &value, &found) == ZENO_RUNTIME_HOST_OK);
  assert(found == 0);

  zeno_runtime_host_buffer original{};
  assert(zeno_runtime_env_current_dir(&original) == ZENO_RUNTIME_HOST_OK);
  assert(original.data != nullptr && original.length > 0);
  std::string originalText = textOf(original);
  zeno_runtime_host_buffer_free(&original);
  assert(::SetCurrentDirectoryA(root.c_str()) != 0);
  zeno_runtime_host_buffer current{};
  assert(zeno_runtime_env_current_dir(&current) == ZENO_RUNTIME_HOST_OK);
  assert(textOf(current).size() > 0);
  zeno_runtime_host_buffer_free(&current);
  assert(::SetCurrentDirectoryA(originalText.c_str()) != 0);
  assert(::SetEnvironmentVariableA("ZENO_WIN_HOST_SMOKE", nullptr) != 0);
}

void testProcess(const std::string &root) {
  assert(zeno_runtime_fs_write_all(byteView(joinPath(root, "marker.txt")),
                                  byteView("marker")) == ZENO_RUNTIME_HOST_OK);
  zeno_runtime_proc_env_entry overrideEntry{
      byteView("ZENO_WIN_CHILD_VALUE"), byteView("child-ok")};
  zeno_runtime_proc_command command{};
  command.abi_version = ZENO_RUNTIME_HOST_OS_ABI_VERSION;
  command.program = byteView("cmd.exe");
  zeno_runtime_bytes args[4] = {
      byteView("/c"),
      byteView("echo %ZENO_WIN_CHILD_VALUE% & type marker.txt"),
      byteView(""),
      byteView(""),
  };
  command.args = args;
  command.arg_count = 2;
  command.current_dir = byteView(root);
  command.env_overrides = &overrideEntry;
  command.env_override_count = 1;
  command.capture_output = 1;
  zeno_runtime_proc_result result{};
  assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
  assert(result.exit_code == 0);
  assert(result.has_signal == 0);
  const std::string stdoutText = textOf(result.stdout_bytes);
  assert(contains(stdoutText, "child-ok"));
  assert(contains(stdoutText, "marker"));
  zeno_runtime_proc_result_free(&result);
  assert(result.stdout_bytes.data == nullptr);

  zeno_runtime_proc_command missing{};
  missing.abi_version = ZENO_RUNTIME_HOST_OS_ABI_VERSION;
  missing.program = byteView("zeno-definitely-missing-binary");
  zeno_runtime_proc_result missingResult{};
  assert(zeno_runtime_proc_run(&missing, &missingResult) ==
         ZENO_RUNTIME_HOST_NOT_FOUND);
  zeno_runtime_proc_result_free(&missingResult);
}

int checkInheritedStreams(const char *handleText) {
  const auto unrelated = reinterpret_cast<HANDLE>(
      static_cast<uintptr_t>(std::stoull(handleText)));
  if (::SetEvent(unrelated)) return 1;
  char input = 0;
  DWORD count = 0;
  if (!::ReadFile(::GetStdHandle(STD_INPUT_HANDLE), &input, 1, &count, nullptr) ||
      count != 1 || input != 'x') return 2;
  if (!::WriteFile(::GetStdHandle(STD_OUTPUT_HANDLE), "out", 3, &count, nullptr) ||
      count != 3) return 3;
  if (!::WriteFile(::GetStdHandle(STD_ERROR_HANDLE), "err", 3, &count, nullptr) ||
      count != 3) return 4;
  return 0;
}

void testCapturedHandleInheritance() {
  wchar_t image[32768];
  const DWORD length = ::GetModuleFileNameW(nullptr, image, 32768);
  assert(length > 0 && length < 32768);
  const auto imageLength = static_cast<int>(length);
  const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, image, imageLength, nullptr, 0, nullptr, nullptr);
  assert(bytes > 0);
  std::string executable(static_cast<size_t>(bytes), '\0');
  assert(::WideCharToMultiByte(CP_UTF8, 0, image, imageLength, executable.data(), bytes,
                               nullptr, nullptr) == bytes);

  SECURITY_ATTRIBUTES security{};
  security.nLength = sizeof(security);
  security.bInheritHandle = TRUE;
  const HANDLE unrelated = ::CreateEventW(&security, TRUE, FALSE, nullptr);
  assert(unrelated != nullptr);
  const std::string handleText = std::to_string(reinterpret_cast<uintptr_t>(unrelated));
  HANDLE readEnd = nullptr;
  HANDLE writeEnd = nullptr;
  assert(::CreatePipe(&readEnd, &writeEnd, nullptr, 0));
  DWORD count = 0;
  assert(::WriteFile(writeEnd, "x", 1, &count, nullptr) && count == 1);
  assert(::CloseHandle(writeEnd));
  const HANDLE savedInput = ::GetStdHandle(STD_INPUT_HANDLE);
  assert(::SetStdHandle(STD_INPUT_HANDLE, readEnd));

  zeno_runtime_bytes args[] = {byteView("--check-inherited-streams"), byteView(handleText)};
  zeno_runtime_proc_command command{};
  command.abi_version = ZENO_RUNTIME_HOST_OS_ABI_VERSION;
  command.program = byteView(executable);
  command.args = args;
  command.arg_count = 2;
  command.capture_output = 1;
  zeno_runtime_proc_result result{};
  assert(zeno_runtime_proc_run(&command, &result) == ZENO_RUNTIME_HOST_OK);
  assert(result.exit_code == 0 && result.has_signal == 0);
  assert(textOf(result.stdout_bytes) == "out" && textOf(result.stderr_bytes) == "err");
  assert(::WaitForSingleObject(unrelated, 0) == WAIT_TIMEOUT);
  assert(::GetHandleInformation(readEnd, &count) && (count & HANDLE_FLAG_INHERIT) == 0);
  zeno_runtime_proc_result_free(&result);
  assert(::SetStdHandle(STD_INPUT_HANDLE, savedInput));
  assert(::CloseHandle(readEnd));
  assert(::CloseHandle(unrelated));
}

void testTime() {
  uint64_t nanos = 0;
  assert(zeno_runtime_time_monotonic_nanos(&nanos) == ZENO_RUNTIME_HOST_OK);
  assert(nanos > 0);
  uint64_t first = nanos;
  assert(zeno_runtime_time_monotonic_nanos(&nanos) == ZENO_RUNTIME_HOST_OK);
  assert(nanos >= first);
  uint64_t seconds = 0;
  assert(zeno_runtime_time_wall_unix_secs(&seconds) == ZENO_RUNTIME_HOST_OK);
  assert(seconds > 1600000000);
}

} // namespace

int main(int argc, char **argv) {
  if (argc == 3 && std::strcmp(argv[1], "--check-inherited-streams") == 0) {
    return checkInheritedStreams(argv[2]);
  }
  testConcurrentArgumentLookup();
  testStandardInput();
  testMissingStandardStreams();
  char suffix[64];
  assert(std::snprintf(suffix, sizeof(suffix), "/zeno-win-smoke-%lu-%llu",
                       static_cast<unsigned long>(::GetCurrentProcessId()),
                       static_cast<unsigned long long>(
                           static_cast<uint64_t>(::GetTickCount64()))) > 0);
  const std::string root = tempRoot() + suffix;
  testFilesystem(root);
  testEnvironmentAndDirectory(root);
  testProcess(root);
  testCapturedHandleInheritance();
  testTime();
  assert(zeno_runtime_fs_remove_dir_all(byteView(root)) == ZENO_RUNTIME_HOST_OK);
  int32_t exists = 0;
  assert(zeno_runtime_fs_exists(byteView(root), &exists) == ZENO_RUNTIME_HOST_OK);
  assert(exists == 0);
  std::puts("zeno runtime host_os windows smoke test passed");
  return 0;
}
