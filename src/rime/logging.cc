//
// Copyright RIME Developers
// Distributed under the BSD License
//

#include <rime/build_config.h>

#ifdef RIME_ENABLE_LOGGING

#include "rime/logging.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace rime {
namespace {

namespace fs = std::filesystem;

#ifdef RIME_ALSO_LOG_TO_STDERR
constexpr bool kAlsoLogToStderr = true;
#else
constexpr bool kAlsoLogToStderr = false;
#endif

constexpr int kSeverityFileCount = 4;
constexpr int kInfoRank = 0;
constexpr int kWarningRank = 1;
constexpr int kErrorRank = 2;
constexpr int kFatalRank = 3;

const char* const kSeverityFileNames[kSeverityFileCount] = {"INFO", "WARNING",
                                                            "ERROR", "FATAL"};

std::mutex g_mutex;
std::shared_ptr<LogSink> g_default_sink;
std::shared_ptr<LogSink> g_custom_sink;
bool g_initialized = false;
bool g_default_log_to_stderr = true;
std::vector<std::string> g_default_directories;
std::atomic<int> g_min_log_level{kInfoRank};
std::atomic<int> g_vlog_level{0};

int SeverityRank(LogSeverity severity) {
  return static_cast<int>(severity);
}

int ClampMinLevel(int level) {
  if (level <= kInfoRank)
    return kInfoRank;
  if (level >= kFatalRank)
    return kFatalRank;
  return level;
}

char LevelChar(LogSeverity severity) {
  switch (severity) {
    case LogSeverity::Info:
      return 'I';
    case LogSeverity::Warning:
      return 'W';
    case LogSeverity::Error:
      return 'E';
    case LogSeverity::Fatal:
      return 'F';
  }
  std::abort();
}

const char* LevelName(LogSeverity severity) {
  switch (severity) {
    case LogSeverity::Info:
      return "info";
    case LogSeverity::Warning:
      return "warning";
    case LogSeverity::Error:
      return "error";
    case LogSeverity::Fatal:
      return "critical";
  }
  std::abort();
}

#ifndef _WIN32
const char* LevelColor(LogSeverity severity) {
  switch (severity) {
    case LogSeverity::Info:
      return "\x1b[32m";
    case LogSeverity::Warning:
      return "\x1b[33m";
    case LogSeverity::Error:
      return "\x1b[31m";
    case LogSeverity::Fatal:
      return "\x1b[1;31m";
  }
  std::abort();
}
#endif

std::string ToUtf8(const fs::path& path) {
#if defined(__cpp_lib_char8_t)
  const auto value = path.u8string();
  return std::string(value.begin(), value.end());
#else
  return path.u8string();
#endif
}

fs::path ToPath(const std::string& utf8_path) {
#ifdef _WIN32
#if defined(__cpp_lib_char8_t)
  // u8path() is deprecated in C++20; the path constructor accepts u8string.
  return fs::path(std::u8string(utf8_path.begin(), utf8_path.end()));
#else
  return fs::u8path(utf8_path);
#endif
#else
  return fs::path(utf8_path);
#endif
}

std::string CurrentTimestamp() {
  std::time_t now = std::time(nullptr);
  std::tm tm = {};
#ifdef _WIN32
  localtime_s(&tm, &now);
#else
  localtime_r(&now, &tm);
#endif
  char buffer[32] = {};
  std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &tm);
  return buffer;
}

std::string CurrentTime() {
  using namespace std::chrono;
  const auto now = system_clock::now();
  const auto millis =
      duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
  const std::time_t seconds = system_clock::to_time_t(now);
  std::tm tm = {};
#ifdef _WIN32
  localtime_s(&tm, &seconds);
#else
  localtime_r(&seconds, &tm);
#endif
  char buffer[32] = {};
  std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &tm);
  char result[40] = {};
  std::snprintf(result, sizeof(result), "%s.%03d", buffer,
                static_cast<int>(millis));
  return result;
}

std::string CurrentPid() {
#ifdef _WIN32
  return std::to_string(_getpid());
#else
  return std::to_string(getpid());
#endif
}

std::string Basename(const char* path) {
  if (path == nullptr)
    return "";
  return ToUtf8(ToPath(path).filename());
}

std::vector<fs::path> CandidateDirectories(const char* log_dir) {
  std::vector<fs::path> directories;
  if (log_dir != nullptr && log_dir[0] == '\0')
    return directories;

  if (log_dir != nullptr) {
    directories.push_back(ToPath(log_dir));
    return directories;
  }

  std::error_code ec;
  const auto temp_dir = fs::temp_directory_path(ec);
  if (!ec && !temp_dir.empty())
    directories.push_back(temp_dir);

  const auto current_dir = fs::current_path(ec);
  if (!ec && !current_dir.empty())
    directories.push_back(current_dir);

  std::vector<fs::path> unique_directories;
  for (const auto& directory : directories) {
    if (std::find(unique_directories.begin(), unique_directories.end(),
                  directory) == unique_directories.end()) {
      unique_directories.push_back(directory);
    }
  }
  return unique_directories;
}

bool EnsureLogDirectory(const fs::path& directory) {
  std::error_code ec;
  fs::create_directories(directory, ec);
  std::error_code exists_ec;
  if (ec && !fs::exists(directory, exists_ec)) {
    std::fprintf(stderr, "Rime: failed to create log directory %s: %s\n",
                 ToUtf8(directory).c_str(), ec.message().c_str());
    return false;
  }

  // Files are created lazily, so verify writability up front; otherwise a
  // read-only candidate directory would prevent falling back to the next one.
  const auto probe = directory / ToPath(".rime-log-probe." + CurrentPid());
  std::ofstream stream(probe, std::ios::app | std::ios::binary);
  if (!stream.is_open()) {
    std::fprintf(stderr, "Rime: log directory %s is not writable.\n",
                 ToUtf8(directory).c_str());
    return false;
  }
  stream.close();
  fs::remove(probe, ec);
  return true;
}

void RefreshSymlink(const fs::path& directory,
                    const std::string& app_name,
                    const std::string& severity,
                    const std::string& file_name) {
  const auto link_path = directory / ToPath(app_name + "." + severity);
  std::error_code ec;
  fs::remove(link_path, ec);

  ec.clear();
  fs::create_symlink(ToPath(file_name), link_path, ec);
#ifdef _WIN32
  if (ec) {
    // Creating symlinks on Windows often requires elevated privileges.
    // A hard link to the current log file is a useful fallback.
    ec.clear();
    fs::create_hard_link(directory / ToPath(file_name), link_path, ec);
  }
#endif
  if (ec) {
    std::fprintf(stderr, "Rime: failed to create log symlink %s: %s\n",
                 ToUtf8(link_path).c_str(), ec.message().c_str());
  }
}

std::string FormatLine(const std::string& app_name,
                       LogSeverity severity,
                       const char* file,
                       int line,
                       const std::string& message) {
  std::string result;
  result.reserve(message.size() + 96);
  result += '[';
  result += CurrentTime();
  result += "] [";
  result += app_name;
  result += "] [";
  result += LevelName(severity);
  result += "] [";
  result += Basename(file);
  result += ':';
  result += std::to_string(line);
  result += "] ";
  result += message;
  return result;
}

void WriteStderr(LogSeverity severity, const std::string& line) {
#ifdef _WIN32
  static_cast<void>(severity);
  // Write to the process-wide stderr handle rather than the CRT descriptor:
  // librime may be loaded with a different C runtime than its host, and the
  // handle is what a host or launcher redirects.
  std::string text = line;
  text.push_back('\n');
  HANDLE handle = ::GetStdHandle(STD_ERROR_HANDLE);
  if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
    std::fwrite(text.data(), 1, text.size(), stderr);
    std::fflush(stderr);
    return;
  }
  DWORD mode = 0;
  if (::GetConsoleMode(handle, &mode)) {
    const int length = ::MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (length > 0) {
      std::wstring wide(static_cast<std::wstring::size_type>(length), L'\0');
      ::MultiByteToWideChar(CP_UTF8, 0, text.data(),
                            static_cast<int>(text.size()), wide.data(), length);
      DWORD written = 0;
      ::WriteConsoleW(handle, wide.data(), static_cast<DWORD>(wide.size()),
                      &written, nullptr);
      return;
    }
  }
  // A pipe or a file takes the UTF-8 bytes the rest of librime uses.
  DWORD written = 0;
  ::WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written,
              nullptr);
#else
  if (::isatty(STDERR_FILENO)) {
    std::fprintf(stderr, "%s%s\x1b[0m\n", LevelColor(severity), line.c_str());
  } else {
    std::fprintf(stderr, "%s\n", line.c_str());
  }
  std::fflush(stderr);
#endif
}

// The built-in backend.  It reproduces the glog-style files, links and stderr
// mirroring that librime used before the log facade was introduced.  Files are
// opened on demand, so a severity that is never logged leaves no file behind.
class DefaultLogSink : public LogSink {
 public:
  DefaultLogSink(std::string app_name,
                 fs::path directory,
                 const std::string& timestamp,
                 const std::string& pid,
                 bool file_logging,
                 bool stderr_enabled,
                 bool stderr_all)
      : app_name_(std::move(app_name)),
        directory_(std::move(directory)),
        file_logging_(file_logging),
        stderr_enabled_(stderr_enabled),
        stderr_all_(stderr_all) {
    if (!file_logging_)
      return;
    for (int i = 0; i < kSeverityFileCount; ++i) {
      files_[i].file_name = app_name_ + "." + timestamp + "." + pid + "." +
                            kSeverityFileNames[i] + ".log";
      files_[i].file_path = directory_ / ToPath(files_[i].file_name);
    }
  }

  ~DefaultLogSink() override { Flush(); }

  void Log(LogSeverity severity,
           const char* file,
           int line,
           const std::string& message) override {
    const int rank = SeverityRank(severity);

    std::lock_guard<std::mutex> lock(mutex_);
    const bool to_stderr =
        stderr_enabled_ && (stderr_all_ || rank >= kErrorRank);
    // logcat stamps its own time, pid, tag and priority, so it receives the
    // bare message; the formatted line is only built for files and stderr.
    if (file_logging_ || to_stderr) {
      const std::string formatted =
          FormatLine(app_name_, severity, file, line, message);
      for (int i = 0; i < kSeverityFileCount; ++i) {
        // A message is written to its own severity file and to every
        // lower-severity file, just like glog's LogToAllLogfiles().
        if (rank >= i)
          WriteToFile(i, formatted);
      }
      if (to_stderr)
        WriteStderr(severity, formatted);
    }
#ifdef __ANDROID__
    WriteLogcat(severity, message);
#endif
    // glog flushes WARNING and above immediately (--logbuflevel defaults to 0).
    if (rank >= kWarningRank)
      FlushLocked();
  }

  void Flush() override {
    std::lock_guard<std::mutex> lock(mutex_);
    FlushLocked();
  }

 private:
  struct SeverityFile {
    std::string file_name;
    fs::path file_path;
    std::ofstream stream;
    bool open = false;
    bool failed = false;
  };

  void WriteToFile(int index, const std::string& formatted) {
    if (!file_logging_ || !EnsureOpen(index))
      return;
    files_[index].stream << formatted << '\n';
  }

  // Called with mutex_ held.  The first message for a severity creates its
  // file and link, matching glog's lazily created log files.
  bool EnsureOpen(int index) {
    SeverityFile& file = files_[index];
    if (file.open)
      return true;
    if (file.failed)
      return false;

    file.stream.open(file.file_path, std::ios::app | std::ios::binary);
    if (!file.stream.is_open()) {
      file.failed = true;
      std::fprintf(stderr, "Rime: failed to open log file %s\n",
                   ToUtf8(file.file_path).c_str());
      return false;
    }
    std::error_code ec;
    fs::permissions(file.file_path,
                    fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, ec);
    file.open = true;
    RefreshSymlink(directory_, app_name_, kSeverityFileNames[index],
                   file.file_name);
    return true;
  }

  void FlushLocked() {
    for (auto& file : files_) {
      if (file.open)
        file.stream.flush();
    }
    std::fflush(stderr);
  }

#ifdef __ANDROID__
  // logcat takes the priority from the call and adds its own timestamp, pid
  // and tag, so only the message text is passed; a caller selects the printed
  // fields with `adb logcat -v` and filters with `-s` or the priority.
  void WriteLogcat(LogSeverity severity, const std::string& message) {
    int priority = ANDROID_LOG_INFO;
    switch (severity) {
      case LogSeverity::Info:
        priority = ANDROID_LOG_INFO;
        break;
      case LogSeverity::Warning:
        priority = ANDROID_LOG_WARN;
        break;
      case LogSeverity::Error:
        priority = ANDROID_LOG_ERROR;
        break;
      case LogSeverity::Fatal:
        priority = ANDROID_LOG_FATAL;
        break;
    }
    __android_log_write(priority, app_name_.c_str(), message.c_str());
  }
#endif

  std::string app_name_;
  fs::path directory_;
  bool file_logging_;
  bool stderr_enabled_;
  bool stderr_all_;
  std::array<SeverityFile, kSeverityFileCount> files_;
  std::mutex mutex_;
};

struct DefaultSinkBuildResult {
  std::shared_ptr<LogSink> sink;
  std::vector<std::string> directories;
  bool log_to_stderr = true;
};

DefaultSinkBuildResult BuildDefaultSink(const char* app_name,
                                        const char* log_dir) {
  DefaultSinkBuildResult result;
  const std::string normalized_app_name =
      (app_name != nullptr && app_name[0] != '\0') ? app_name : "rime";

  bool file_logging = false;
  fs::path log_directory;

  if (log_dir == nullptr || log_dir[0] != '\0') {
    const auto directories = CandidateDirectories(log_dir);
    for (const auto& directory : directories)
      result.directories.push_back(ToUtf8(directory));

    for (const auto& directory : directories) {
      if (!EnsureLogDirectory(directory))
        continue;
      log_directory = directory;
      file_logging = true;
      break;
    }

    if (!file_logging) {
#ifdef __ANDROID__
      std::fprintf(stderr,
                   "Rime: no writable log directory found; logging to "
                   "logcat instead.\n");
#else
      std::fprintf(stderr,
                   "Rime: no writable log directory found; logging to "
                   "stderr instead.\n");
#endif
    }
  }

#if defined(__ANDROID__)
  // Keep writing to logcat even when files are available.
  const bool stderr_enabled = kAlsoLogToStderr;
  const bool stderr_all = true;
#else
  // glog mirrored ERROR and FATAL messages to stderr by default
  // (--stderrthreshold=ERROR) even when a log file was in use.  Keep that
  // behavior unless all messages already go to stderr.
  const bool stderr_enabled = true;
  const bool stderr_all = !(file_logging && !kAlsoLogToStderr);
#endif

  result.sink = std::make_shared<DefaultLogSink>(
      normalized_app_name, log_directory, CurrentTimestamp(), CurrentPid(),
      file_logging, stderr_enabled, stderr_all);
  result.log_to_stderr = !file_logging;
  return result;
}

std::shared_ptr<LogSink> ActiveSinkLocked() {
  return g_custom_sink ? g_custom_sink : g_default_sink;
}

class CallbackLogSink : public LogSink {
 public:
  CallbackLogSink(RimeLogHandler handler, void* user_data)
      : handler_(handler), user_data_(user_data) {}

  void Log(LogSeverity severity,
           const char* file,
           int line,
           const std::string& message) override {
    if (handler_)
      handler_(user_data_, ToRimeLogLevel(severity), file, line,
               message.c_str());
  }

 private:
  static RimeLogLevel ToRimeLogLevel(LogSeverity severity) {
    switch (severity) {
      case LogSeverity::Info:
        return RIME_LOG_INFO;
      case LogSeverity::Warning:
        return RIME_LOG_WARNING;
      case LogSeverity::Error:
        return RIME_LOG_ERROR;
      case LogSeverity::Fatal:
        return RIME_LOG_FATAL;
    }
    std::abort();
  }

  RimeLogHandler handler_;
  void* user_data_;
};

}  // namespace

LogMessage::LogMessage(LogSeverity severity, const char* file, int line)
    : severity_(severity), file_(file), line_(line) {}

LogMessage::~LogMessage() {
  LogMessageToSink(severity_, file_, line_, stream_.str());
}

void InitializeLogging(const char* app_name,
                       int min_log_level,
                       const char* log_dir) {
  bool already_initialized = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_initialized) {
      already_initialized = true;
    } else {
      g_min_log_level.store(ClampMinLevel(min_log_level),
                            std::memory_order_relaxed);
      g_default_directories.clear();
      g_default_log_to_stderr = true;
      // A host that installed a sink before initializing logging has taken
      // over the log output; do not create the built-in log files for it.
      if (!g_custom_sink) {
        auto built = BuildDefaultSink(app_name, log_dir);
        g_default_sink = std::move(built.sink);
        g_default_directories = std::move(built.directories);
        g_default_log_to_stderr = built.log_to_stderr;
      }
      g_initialized = true;
    }
  }

  if (already_initialized) {
    LogMessageToSink(LogSeverity::Warning, __FILE__, __LINE__,
                     "Rime logging is already initialized.");
  }
}

void ShutdownLogging() {
  std::shared_ptr<LogSink> sink;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    sink = ActiveSinkLocked();
    g_default_sink.reset();
    g_custom_sink.reset();
    g_initialized = false;
    g_default_log_to_stderr = true;
    g_default_directories.clear();
    g_min_log_level.store(kInfoRank, std::memory_order_relaxed);
  }
  if (sink) {
    try {
      sink->Flush();
    } catch (const std::exception& ex) {
      std::fprintf(stderr, "Rime: failed to flush logs: %s\n", ex.what());
    } catch (...) {
      std::fprintf(stderr, "Rime: failed to flush logs.\n");
    }
  }
}

bool IsLoggingInitialized() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_initialized;
}

bool IsLogToStderr() {
  std::lock_guard<std::mutex> lock(g_mutex);
  // A custom sink decides where records go; the flag only describes the
  // built-in backend.
  if (g_custom_sink)
    return false;
  return g_default_log_to_stderr;
}

std::vector<std::string> GetLoggingDirectories() {
  std::lock_guard<std::mutex> lock(g_mutex);
  // Only the built-in backend opens log files; a custom sink owns its output.
  if (g_custom_sink)
    return {};
  return g_default_directories;
}

void SetLogSink(std::shared_ptr<LogSink> sink) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_custom_sink = std::move(sink);
}

std::shared_ptr<LogSink> GetLogSink() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return ActiveSinkLocked();
}

bool VlogIsOn(int verbose_level) {
  return verbose_level <= g_vlog_level.load(std::memory_order_relaxed);
}

void SetVlogLevel(int verbose_level) {
  g_vlog_level.store(verbose_level > 0 ? verbose_level : 0,
                     std::memory_order_relaxed);
}

void LogMessageToSink(LogSeverity severity,
                      const char* file,
                      int line,
                      const std::string& message) {
  std::shared_ptr<LogSink> sink;
  int min_log_level = kInfoRank;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    sink = ActiveSinkLocked();
    min_log_level = g_min_log_level.load(std::memory_order_relaxed);
  }

  const char* source_file = file != nullptr ? file : "";
  if (sink) {
    if (SeverityRank(severity) >= min_log_level) {
      try {
        sink->Log(severity, source_file, line, message);
      } catch (const std::exception& ex) {
        std::fprintf(stderr, "Rime: logging failed: %s\n", ex.what());
      } catch (...) {
        std::fprintf(stderr, "Rime: logging failed.\n");
      }
    }
    if (severity == LogSeverity::Fatal) {
      try {
        sink->Flush();
      } catch (const std::exception& ex) {
        std::fprintf(stderr, "Rime: failed to flush logs: %s\n", ex.what());
      } catch (...) {
        std::fprintf(stderr, "Rime: failed to flush logs.\n");
      }
    }
  } else {
    std::string output;
    output += LevelChar(severity);
    output += ' ';
    output += source_file;
    output += ':';
    output += std::to_string(line);
    output += "] ";
    output += message;
    WriteStderr(severity, output);
  }

  if (severity == LogSeverity::Fatal)
    std::abort();
}

}  // namespace rime

#else  // RIME_ENABLE_LOGGING

#include "rime/log_sink.h"

// Logging is compiled out: keep the facade API available as no-ops so that
// callers do not need to know how librime was built.
namespace rime {

void SetLogSink(std::shared_ptr<LogSink> sink) {
  static_cast<void>(sink);
}

std::shared_ptr<LogSink> GetLogSink() {
  return nullptr;
}

}  // namespace rime

#endif  // RIME_ENABLE_LOGGING

RIME_API void RimeSetLogHandler(RimeLogHandler handler, void* user_data) {
#ifdef RIME_ENABLE_LOGGING
  if (handler) {
    rime::SetLogSink(
        std::make_shared<rime::CallbackLogSink>(handler, user_data));
  } else {
    rime::SetLogSink(nullptr);
  }
#else
  static_cast<void>(handler);
  static_cast<void>(user_data);
#endif
}
