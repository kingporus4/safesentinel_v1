#include "media/child_process.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace sentinel::media {
namespace {

#ifdef _WIN32

std::string win_error(std::string_view what, DWORD code) {
  std::string text = std::string(what) + ": ";
  wchar_t* buffer = nullptr;
  const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                      FORMAT_MESSAGE_IGNORE_INSERTS;
  const DWORD length = FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer),
                                      0, nullptr);
  if (length == 0 || buffer == nullptr) {
    return text + "Win32 error " + std::to_string(code);
  }
  std::wstring wide(buffer, length);
  LocalFree(buffer);
  while (!wide.empty() &&
         (wide.back() == L'\r' || wide.back() == L'\n' || wide.back() == L' ')) {
    wide.pop_back();
  }
  if (wide.empty()) {
    return text + "Win32 error " + std::to_string(code);
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                       nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return text + "Win32 error " + std::to_string(code);
  }
  std::string converted(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), converted.data(),
                      size, nullptr, nullptr);
  return text + converted;
}

std::wstring utf8_to_wide(const std::string& text) {
  if (text.empty()) {
    return {};
  }
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                       nullptr, 0);
  if (size <= 0) {
    return {};
  }
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}

// Quotes one argument following the MSVC command-line parsing rules.
void append_quoted_arg(std::wstring& command, const std::wstring& arg) {
  if (!command.empty()) {
    command.push_back(L' ');
  }
  bool needs_quotes = arg.empty();
  for (wchar_t c : arg) {
    if (c == L' ' || c == L'\t' || c == L'"' || c == L'\n' || c == L'\v') {
      needs_quotes = true;
      break;
    }
  }
  if (!needs_quotes) {
    command += arg;
    return;
  }
  command.push_back(L'"');
  std::size_t backslashes = 0;
  for (wchar_t c : arg) {
    if (c == L'\\') {
      ++backslashes;
      continue;
    }
    if (c == L'"') {
      command.append(backslashes * 2 + 1, L'\\');
      command.push_back(L'"');
      backslashes = 0;
      continue;
    }
    command.append(backslashes, L'\\');
    backslashes = 0;
    command.push_back(c);
  }
  command.append(backslashes * 2, L'\\');
  command.push_back(L'"');
}

IoResult read_pipe(HANDLE pipe, std::uint8_t* buffer, std::size_t capacity, std::size_t& bytes_read,
                   int timeout_ms) {
  bytes_read = 0;
  if (pipe == nullptr) {
    return IoResult::eof;
  }
  if (capacity == 0) {
    return IoResult::data;
  }
  const auto start = std::chrono::steady_clock::now();
  const int wait_ms = std::max(timeout_ms, 0);
  for (;;) {
    DWORD available = 0;
    if (PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) == FALSE) {
      const DWORD code = GetLastError();
      if (code == ERROR_BROKEN_PIPE || code == ERROR_PIPE_NOT_CONNECTED) {
        return IoResult::eof;
      }
      if (code == ERROR_INVALID_HANDLE) {
        return IoResult::eof;
      }
      return IoResult::error;
    }
    if (available > 0) {
      const DWORD want = static_cast<DWORD>(
          std::min<std::size_t>(capacity, static_cast<std::size_t>(available)));
      DWORD got = 0;
      if (ReadFile(pipe, buffer, want, &got, nullptr) == FALSE) {
        const DWORD code = GetLastError();
        if (code == ERROR_BROKEN_PIPE) {
          return IoResult::eof;
        }
        return IoResult::error;
      }
      if (got == 0) {
        return IoResult::eof;
      }
      bytes_read = static_cast<std::size_t>(got);
      return IoResult::data;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    if (elapsed >= wait_ms) {
      return IoResult::timeout;
    }
    const auto remaining = static_cast<long long>(wait_ms) - elapsed;
    ::Sleep(static_cast<DWORD>(std::clamp<long long>(remaining, 1, 5)));
  }
}

#else

IoResult read_pipe(int fd, std::uint8_t* buffer, std::size_t capacity, std::size_t& bytes_read,
                   int timeout_ms) {
  bytes_read = 0;
  if (fd < 0) {
    return IoResult::eof;
  }
  if (capacity == 0) {
    return IoResult::data;
  }
  const auto start = std::chrono::steady_clock::now();
  const int wait_ms = std::max(timeout_ms, 0);
  for (;;) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    const int remaining = static_cast<int>(
        std::max<long long>(0, static_cast<long long>(wait_ms) - elapsed));
    pollfd descriptor{};
    descriptor.fd = fd;
    descriptor.events = POLLIN;
    const int ready = ::poll(&descriptor, 1, remaining);
    if (ready < 0) {
      if (errno == EINTR) {
        if (elapsed >= wait_ms) {
          return IoResult::timeout;
        }
        continue;
      }
      return IoResult::error;
    }
    if (ready == 0) {
      return IoResult::timeout;
    }
    if ((descriptor.revents & (POLLIN | POLLHUP)) != 0) {
      const ssize_t count = ::read(fd, buffer, std::min<std::size_t>(capacity, 1u << 20));
      if (count > 0) {
        bytes_read = static_cast<std::size_t>(count);
        return IoResult::data;
      }
      if (count == 0) {
        return IoResult::eof;
      }
      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      return IoResult::error;
    }
    if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0) {
      return IoResult::error;
    }
  }
}

#endif

#ifndef _WIN32

void ignore_sigpipe_once() {
  static std::once_flag flag;
  std::call_once(flag, [] { (void)std::signal(SIGPIPE, SIG_IGN); });
}

#endif

std::string read_env_var(const char* name) {
#ifdef _WIN32
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
    return {};
  }
  std::string result(value);
  std::free(value);
  return result;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string{} : std::string(value);
#endif
}

}  // namespace

ChildProcess::ChildProcess() = default;

ChildProcess::~ChildProcess() { cleanup(0); }

bool ChildProcess::start(const std::string& executable, const std::vector<std::string>& args,
                         std::string& error) {
  if (started()) {
    error = "process already started";
    return false;
  }
  if (executable.empty()) {
    error = "executable path is empty";
    return false;
  }

#ifdef _WIN32
  const std::wstring exe_wide = utf8_to_wide(executable);
  if (exe_wide.empty()) {
    error = "executable path is not valid UTF-8";
    return false;
  }

  HANDLE stdin_read = nullptr;
  HANDLE stdin_write = nullptr;
  HANDLE stdout_read = nullptr;
  HANDLE stdout_write = nullptr;
  HANDLE stderr_read = nullptr;
  HANDLE stderr_write = nullptr;
  const auto close_local = [&] {
    auto close_one = [](HANDLE& handle) {
      if (handle != nullptr) {
        CloseHandle(handle);
        handle = nullptr;
      }
    };
    close_one(stdin_read);
    close_one(stdin_write);
    close_one(stdout_read);
    close_one(stdout_write);
    close_one(stderr_read);
    close_one(stderr_write);
  };
  const auto make_pipe = [&](HANDLE& read_end, HANDLE& write_end) -> bool {
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = static_cast<DWORD>(sizeof(attributes));
    attributes.bInheritHandle = TRUE;
    if (CreatePipe(&read_end, &write_end, &attributes, static_cast<DWORD>(65536)) == FALSE) {
      error = win_error("CreatePipe failed", GetLastError());
      return false;
    }
    return true;
  };
  if (!make_pipe(stdin_read, stdin_write)) {
    close_local();
    return false;
  }
  if (!make_pipe(stdout_read, stdout_write)) {
    close_local();
    return false;
  }
  if (!make_pipe(stderr_read, stderr_write)) {
    close_local();
    return false;
  }
  // Only the child-side ends are inherited, and only via the explicit handle list.
  (void)SetHandleInformation(stdin_write, HANDLE_FLAG_INHERIT, 0);
  (void)SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0);
  (void)SetHandleInformation(stderr_read, HANDLE_FLAG_INHERIT, 0);

  std::wstring command_line;
  append_quoted_arg(command_line, exe_wide);
  for (const std::string& arg : args) {
    append_quoted_arg(command_line, utf8_to_wide(arg));
  }
  std::vector<wchar_t> command_buffer(command_line.begin(), command_line.end());
  command_buffer.push_back(L'\0');

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = static_cast<DWORD>(sizeof(STARTUPINFOEXW));
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  startup.StartupInfo.wShowWindow = SW_HIDE;
  startup.StartupInfo.hStdInput = stdin_read;
  startup.StartupInfo.hStdOutput = stdout_write;
  startup.StartupInfo.hStdError = stderr_write;

  std::array<HANDLE, 3> child_handles{stdin_read, stdout_write, stderr_write};
  SIZE_T attribute_bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_bytes);
  std::vector<unsigned char> attribute_storage(attribute_bytes);
  startup.lpAttributeList =
      reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());
  bool attributes_ok =
      InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attribute_bytes) != FALSE;
  if (attributes_ok) {
    attributes_ok = UpdateProcThreadAttribute(
                        startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                        child_handles.data(), sizeof(child_handles), nullptr, nullptr) != FALSE;
  }
  if (!attributes_ok) {
    error = win_error("failed to set up child handle inheritance", GetLastError());
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    close_local();
    return false;
  }

  PROCESS_INFORMATION process_info{};
  const DWORD flags =
      CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
  const BOOL created =
      CreateProcessW(exe_wide.c_str(), command_buffer.data(), nullptr, nullptr, TRUE, flags,
                     nullptr, nullptr, reinterpret_cast<LPSTARTUPINFOW>(&startup), &process_info);
  const DWORD create_error = created ? 0 : GetLastError();
  DeleteProcThreadAttributeList(startup.lpAttributeList);
  // The parent must not keep the child-side pipe ends open or EOF never arrives.
  CloseHandle(stdin_read);
  stdin_read = nullptr;
  CloseHandle(stdout_write);
  stdout_write = nullptr;
  CloseHandle(stderr_write);
  stderr_write = nullptr;
  if (created == FALSE) {
    close_local();
    error = win_error("CreateProcess failed for '" + executable + "'", create_error);
    return false;
  }

  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job != nullptr) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits,
                                sizeof(limits)) == FALSE ||
        AssignProcessToJobObject(job, process_info.hProcess) == FALSE) {
      CloseHandle(job);
      job = nullptr;
    }
  }
  ResumeThread(process_info.hThread);
  CloseHandle(process_info.hThread);

  process_ = process_info.hProcess;
  job_ = job;
  stdin_write_ = stdin_write;
  stdout_read_ = stdout_read;
  stderr_read_ = stderr_read;
  return true;
#else
  ignore_sigpipe_once();
  int stdin_pipe[2] = {-1, -1};
  int stdout_pipe[2] = {-1, -1};
  int stderr_pipe[2] = {-1, -1};
  const auto close_pipe = [](int fds[2]) {
    if (fds[0] >= 0) {
      ::close(fds[0]);
      fds[0] = -1;
    }
    if (fds[1] >= 0) {
      ::close(fds[1]);
      fds[1] = -1;
    }
  };
  const auto make_pipe = [&](int fds[2]) -> bool {
    if (::pipe(fds) != 0) {
      error = std::string("pipe failed: ") + std::strerror(errno);
      return false;
    }
    for (int i = 0; i < 2; ++i) {
      const int flags = ::fcntl(fds[i], F_GETFD);
      if (flags < 0 || ::fcntl(fds[i], F_SETFD, flags | FD_CLOEXEC) < 0) {
        error = std::string("fcntl failed: ") + std::strerror(errno);
        close_pipe(fds);
        return false;
      }
    }
    return true;
  };
  if (!make_pipe(stdin_pipe)) {
    return false;
  }
  if (!make_pipe(stdout_pipe)) {
    close_pipe(stdin_pipe);
    return false;
  }
  if (!make_pipe(stderr_pipe)) {
    close_pipe(stdin_pipe);
    close_pipe(stdout_pipe);
    return false;
  }
  // Close-on-exec error pipe: the child reports a failed execve() errno here,
  // so start() can fail synchronously instead of returning a doomed child.
  int exec_pipe[2] = {-1, -1};
  if (!make_pipe(exec_pipe)) {
    close_pipe(stdin_pipe);
    close_pipe(stdout_pipe);
    close_pipe(stderr_pipe);
    return false;
  }

  std::vector<char*> argv;
  argv.reserve(args.size() + 2);
  argv.push_back(const_cast<char*>(executable.c_str()));
  for (const std::string& arg : args) {
    argv.push_back(const_cast<char*>(arg.c_str()));
  }
  argv.push_back(nullptr);
  const bool use_path = executable.find('/') == std::string::npos;

  const pid_t pid = ::fork();
  if (pid < 0) {
    error = std::string("fork failed: ") + std::strerror(errno);
    close_pipe(exec_pipe);
    close_pipe(stdin_pipe);
    close_pipe(stdout_pipe);
    close_pipe(stderr_pipe);
    return false;
  }
  if (pid == 0) {
    (void)::setpgid(0, 0);
    (void)::dup2(stdin_pipe[0], STDIN_FILENO);
    (void)::dup2(stdout_pipe[1], STDOUT_FILENO);
    (void)::dup2(stderr_pipe[1], STDERR_FILENO);
    const int pipe_fds[7] = {stdin_pipe[0],  stdin_pipe[1],  stdout_pipe[0], stdout_pipe[1],
                             stderr_pipe[0], stderr_pipe[1], exec_pipe[0]};
    for (int fd : pipe_fds) {
      if (fd > STDERR_FILENO) {
        ::close(fd);
      }
    }
    if (use_path) {
      ::execvp(argv[0], argv.data());
    } else {
      ::execv(argv[0], argv.data());
    }
    const int exec_errno = errno;
    static constexpr char kExecFailed[] =
        "SMEDIA event=fatal message=failed to execute media child\n";
    const ssize_t ignored = ::write(STDERR_FILENO, kExecFailed, sizeof(kExecFailed) - 1);
    (void)ignored;
    // exec_pipe[1] is close-on-exec, so it is open only on exec failure.
    const ssize_t reported = ::write(exec_pipe[1], &exec_errno, sizeof(exec_errno));
    (void)reported;
    ::_exit(127);
  }

  ::close(exec_pipe[1]);
  int exec_errno = 0;
  ssize_t report_size = 0;
  do {
    report_size = ::read(exec_pipe[0], &exec_errno, sizeof(exec_errno));
  } while (report_size < 0 && errno == EINTR);
  ::close(exec_pipe[0]);

  ::close(stdin_pipe[0]);
  ::close(stdout_pipe[1]);
  ::close(stderr_pipe[1]);

  if (report_size > 0) {
    error = std::string("failed to execute '") + executable + "': " + std::strerror(exec_errno);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    ::close(stdin_pipe[1]);
    ::close(stdout_pipe[0]);
    ::close(stderr_pipe[0]);
    return false;
  }

  (void)::setpgid(pid, pid);

  stdin_write_ = stdin_pipe[1];
  stdout_read_ = stdout_pipe[0];
  stderr_read_ = stderr_pipe[0];
  pid_ = static_cast<int>(pid);
  reaped_ = false;
  cached_exit_code_ = -1;
  return true;
#endif
}

bool ChildProcess::write_stdin(std::string_view data, std::string& error) {
  if (data.empty()) {
    return true;
  }
#ifdef _WIN32
  if (stdin_write_ == nullptr) {
    error = "child stdin is not open";
    return false;
  }
  HANDLE pipe = static_cast<HANDLE>(stdin_write_);
  std::size_t offset = 0;
  while (offset < data.size()) {
    const DWORD chunk =
        static_cast<DWORD>(std::min<std::size_t>(data.size() - offset, 1u << 20));
    DWORD written = 0;
    if (WriteFile(pipe, data.data() + offset, chunk, &written, nullptr) == FALSE) {
      error = win_error("write to child stdin failed", GetLastError());
      return false;
    }
    if (written == 0) {
      error = "zero-byte write to child stdin";
      return false;
    }
    offset += static_cast<std::size_t>(written);
  }
  return true;
#else
  ignore_sigpipe_once();
  if (stdin_write_ < 0) {
    error = "child stdin is not open";
    return false;
  }
  std::size_t offset = 0;
  while (offset < data.size()) {
    const ssize_t written = ::write(stdin_write_, data.data() + offset, data.size() - offset);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      error = errno == EPIPE ? std::string("child stdin is closed")
                             : std::string("write to child stdin failed: ") + std::strerror(errno);
      return false;
    }
    offset += static_cast<std::size_t>(written);
  }
  return true;
#endif
}

void ChildProcess::close_stdin() {
#ifdef _WIN32
  if (stdin_write_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(stdin_write_));
    stdin_write_ = nullptr;
  }
#else
  if (stdin_write_ >= 0) {
    ::close(stdin_write_);
    stdin_write_ = -1;
  }
#endif
}

IoResult ChildProcess::read_stdout(std::uint8_t* buffer, std::size_t capacity,
                                   std::size_t& bytes_read, int timeout_ms) {
#ifdef _WIN32
  return read_pipe(static_cast<HANDLE>(stdout_read_), buffer, capacity, bytes_read, timeout_ms);
#else
  return read_pipe(stdout_read_, buffer, capacity, bytes_read, timeout_ms);
#endif
}

IoResult ChildProcess::read_stderr(std::uint8_t* buffer, std::size_t capacity,
                                   std::size_t& bytes_read, int timeout_ms) {
#ifdef _WIN32
  return read_pipe(static_cast<HANDLE>(stderr_read_), buffer, capacity, bytes_read, timeout_ms);
#else
  return read_pipe(stderr_read_, buffer, capacity, bytes_read, timeout_ms);
#endif
}

bool ChildProcess::wait_for_exit(int timeout_ms, int* exit_code) {
#ifdef _WIN32
  if (process_ == nullptr) {
    if (exit_code != nullptr) {
      *exit_code = -1;
    }
    return false;
  }
  HANDLE process = static_cast<HANDLE>(process_);
  const DWORD wait = timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms);
  if (WaitForSingleObject(process, wait) != WAIT_OBJECT_0) {
    return false;
  }
  DWORD code = 0;
  if (GetExitCodeProcess(process, &code) == FALSE) {
    if (exit_code != nullptr) {
      *exit_code = -1;
    }
    return true;
  }
  if (exit_code != nullptr) {
    *exit_code = static_cast<int>(code);
  }
  return true;
#else
  if (pid_ <= 0) {
    if (exit_code != nullptr) {
      *exit_code = -1;
    }
    return false;
  }
  if (reaped_) {
    if (exit_code != nullptr) {
      *exit_code = cached_exit_code_;
    }
    return true;
  }
  const auto start = std::chrono::steady_clock::now();
  for (;;) {
    int status = 0;
    const pid_t result = ::waitpid(pid_, &status, WNOHANG);
    if (result == pid_) {
      reaped_ = true;
      if (WIFEXITED(status)) {
        cached_exit_code_ = WEXITSTATUS(status);
      } else if (WIFSIGNALED(status)) {
        cached_exit_code_ = 128 + WTERMSIG(status);
      } else {
        cached_exit_code_ = -1;
      }
      if (exit_code != nullptr) {
        *exit_code = cached_exit_code_;
      }
      return true;
    }
    if (result < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (errno == ECHILD) {
        reaped_ = true;
        if (exit_code != nullptr) {
          *exit_code = cached_exit_code_;
        }
        return true;
      }
      if (exit_code != nullptr) {
        *exit_code = -1;
      }
      return false;
    }
    if (timeout_ms >= 0) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
      if (elapsed >= timeout_ms) {
        return false;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
#endif
}

bool ChildProcess::alive() {
#ifdef _WIN32
  if (process_ == nullptr) {
    return false;
  }
  return WaitForSingleObject(static_cast<HANDLE>(process_), 0) == WAIT_TIMEOUT;
#else
  if (pid_ <= 0 || reaped_) {
    return false;
  }
  return !wait_for_exit(0, nullptr);
#endif
}

void ChildProcess::kill() {
#ifdef _WIN32
  if (job_ != nullptr) {
    (void)TerminateJobObject(static_cast<HANDLE>(job_), 1);
  }
  if (process_ != nullptr) {
    (void)TerminateProcess(static_cast<HANDLE>(process_), 1);
  }
#else
  if (pid_ > 0 && !reaped_) {
    if (::kill(-pid_, SIGKILL) != 0) {
      (void)::kill(pid_, SIGKILL);
    }
    (void)::kill(static_cast<pid_t>(pid_), SIGKILL);
  }
#endif
}

#ifdef _WIN32
void ChildProcess::close_handles() {
  if (stdin_write_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(stdin_write_));
    stdin_write_ = nullptr;
  }
  if (stdout_read_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(stdout_read_));
    stdout_read_ = nullptr;
  }
  if (stderr_read_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(stderr_read_));
    stderr_read_ = nullptr;
  }
  if (process_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(process_));
    process_ = nullptr;
  }
  if (job_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(job_));
    job_ = nullptr;
  }
}
#endif

void ChildProcess::cleanup(int graceful_ms) {
  close_stdin();
#ifdef _WIN32
  if (process_ != nullptr) {
    if (!wait_for_exit(std::max(graceful_ms, 0))) {
      kill();
      (void)wait_for_exit(-1);
    }
  }
  close_handles();
#else
  if (pid_ > 0) {
    if (!wait_for_exit(std::max(graceful_ms, 0))) {
      kill();
      (void)wait_for_exit(-1);
    }
  }
  if (stdout_read_ >= 0) {
    ::close(stdout_read_);
    stdout_read_ = -1;
  }
  if (stderr_read_ >= 0) {
    ::close(stderr_read_);
    stderr_read_ = -1;
  }
  pid_ = -1;
  reaped_ = false;
  cached_exit_code_ = -1;
#endif
}

bool ChildProcess::started() const {
#ifdef _WIN32
  return process_ != nullptr;
#else
  return pid_ > 0;
#endif
}

std::string default_media_child_executable() {
  const std::string override_path = read_env_var("SAFE_SENTINEL_MEDIA_CHILD");
  if (!override_path.empty()) {
    return override_path;
  }
  namespace fs = std::filesystem;
  fs::path self_path;
#ifdef _WIN32
  std::wstring buffer(260, L'\0');
  for (;;) {
    const DWORD length =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) {
      self_path.clear();
      break;
    }
    if (static_cast<std::size_t>(length) < buffer.size()) {
      buffer.resize(static_cast<std::size_t>(length));
      self_path = fs::path(buffer);
      break;
    }
    buffer.resize(buffer.size() * 2);
  }
#else
  std::array<char, 4096> buffer{};
  const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
  if (length > 0) {
    self_path = fs::path(std::string(buffer.data(), static_cast<std::size_t>(length)));
  }
#endif
  const fs::path directory = self_path.empty() ? fs::current_path() : self_path.parent_path();
#ifdef _WIN32
  constexpr const char* kChildName = "sentinel-media-child.exe";
#else
  constexpr const char* kChildName = "sentinel-media-child";
#endif
  return (directory / kChildName).string();
}

}  // namespace sentinel::media
