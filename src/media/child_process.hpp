#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sentinel::media {

enum class IoResult {
  data,
  eof,
  timeout,
  error,
};

// Cross-platform child process with stdin/stdout/stderr pipes. The child is
// placed in its own process group (POSIX) or kill-on-close Job Object (Windows)
// so neither normal stop nor an engine crash leaves an orphan decoder behind.
class ChildProcess {
 public:
  ChildProcess();
  ~ChildProcess();

  ChildProcess(const ChildProcess&) = delete;
  ChildProcess& operator=(const ChildProcess&) = delete;

  // Starts `executable` with `args` (argv[0] is the executable path). `error`
  // receives a human-readable reason on failure.
  bool start(const std::string& executable, const std::vector<std::string>& args,
             std::string& error);
  bool write_stdin(std::string_view data, std::string& error);
  void close_stdin();

  // Waits up to timeout_ms for up to `capacity` bytes. `bytes_read` is set to
  // the number of bytes produced (0 for eof/timeout/error).
  IoResult read_stdout(std::uint8_t* buffer, std::size_t capacity, std::size_t& bytes_read,
                       int timeout_ms);
  IoResult read_stderr(std::uint8_t* buffer, std::size_t capacity, std::size_t& bytes_read,
                       int timeout_ms);

  // Waits for process exit. timeout_ms < 0 waits indefinitely. Returns true if
  // the process has exited, storing its exit code when `exit_code` is non-null
  // (POSIX: 128 + signal when killed by a signal).
  bool wait_for_exit(int timeout_ms, int* exit_code = nullptr);
  [[nodiscard]] bool alive();
  void kill();
  // Closes stdin, waits up to graceful_ms for exit, kills if needed, reaps the
  // process and closes all handles. Idempotent.
  void cleanup(int graceful_ms);

  [[nodiscard]] bool started() const;

 private:
#ifdef _WIN32
  void close_handles();
  void* process_ = nullptr;
  void* job_ = nullptr;
  void* stdin_write_ = nullptr;
  void* stdout_read_ = nullptr;
  void* stderr_read_ = nullptr;
#else
  int stdin_write_ = -1;
  int stdout_read_ = -1;
  int stderr_read_ = -1;
  int pid_ = -1;
  bool reaped_ = false;
  int cached_exit_code_ = -1;
#endif
};

// Absolute path of the `sentinel-media-child` executable next to the running
// binary. The SAFE_SENTINEL_MEDIA_CHILD environment variable overrides it.
std::string default_media_child_executable();

}  // namespace sentinel::media
