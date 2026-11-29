//
// Copyright RIME Developers
// Distributed under the BSD License
//

#include <rime/build_config.h>

#ifdef RIME_ENABLE_LOGGING

#include <gtest/gtest.h>

#include <rime/logging.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

int ProcessId() {
#ifdef _WIN32
  return _getpid();
#else
  return getpid();
#endif
}

#ifdef _WIN32
class ScopedWin32Handle {
 public:
  explicit ScopedWin32Handle(HANDLE handle) : handle_(handle) {}
  ~ScopedWin32Handle() {
    if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE)
      ::CloseHandle(handle_);
  }

  ScopedWin32Handle(const ScopedWin32Handle&) = delete;
  ScopedWin32Handle& operator=(const ScopedWin32Handle&) = delete;

  HANDLE get() const { return handle_; }

 private:
  HANDLE handle_;
};

class ScopedStderrHandle {
 public:
  explicit ScopedStderrHandle(HANDLE replacement)
      : previous_(::GetStdHandle(STD_ERROR_HANDLE)),
        replaced_(::SetStdHandle(STD_ERROR_HANDLE, replacement) != 0) {}
  ~ScopedStderrHandle() {
    if (replaced_)
      ::SetStdHandle(STD_ERROR_HANDLE, previous_);
  }

  ScopedStderrHandle(const ScopedStderrHandle&) = delete;
  ScopedStderrHandle& operator=(const ScopedStderrHandle&) = delete;

  bool replaced() const { return replaced_; }

 private:
  HANDLE previous_;
  bool replaced_;
};
#endif

class CollectingSink : public rime::LogSink {
 public:
  void Log(rime::LogSeverity severity,
           const char* file,
           int line,
           const std::string& message) override {
    static_cast<void>(file);
    static_cast<void>(line);
    std::lock_guard<std::mutex> lock(mutex_);
    severities_.push_back(severity);
    messages_.push_back(message);
  }

  std::vector<rime::LogSeverity> severities() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return severities_;
  }

  std::vector<std::string> messages() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return messages_;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<rime::LogSeverity> severities_;
  std::vector<std::string> messages_;
};

struct CLogRecords {
  std::mutex mutex;
  std::vector<int> levels;
  std::vector<std::string> messages;
};

void CollectCLogRecord(void* context,
                       RimeLogLevel level,
                       const char* file,
                       int line,
                       const char* message) {
  auto* records = static_cast<CLogRecords*>(context);
  static_cast<void>(file);
  static_cast<void>(line);
  std::lock_guard<std::mutex> lock(records->mutex);
  records->levels.push_back(static_cast<int>(level));
  records->messages.emplace_back(message != nullptr ? message : "");
}

class LoggingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rime::ShutdownLogging();
    log_dir_ = fs::temp_directory_path() /
               ("rime-logging-test-" + std::to_string(ProcessId()));
    std::error_code ec;
    fs::remove_all(log_dir_, ec);
    rime::InitializeLogging("rime.logging.test", 0, log_dir_.string().c_str());
    ASSERT_TRUE(rime::IsLoggingInitialized());
    ASSERT_EQ(1u, rime::GetLoggingDirectories().size());
  }

  void TearDown() override {
    rime::ShutdownLogging();
    // Restore the state set up by rime_test_main.cc's global environment.
    rime::InitializeLogging("rime.test", 0, nullptr);
    std::error_code ec;
    fs::remove_all(log_dir_, ec);
  }

  std::vector<fs::path> LogFiles() const {
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(log_dir_)) {
      if (entry.is_regular_file() && !entry.is_symlink() &&
          entry.path().extension().string() == ".log") {
        files.push_back(entry.path());
      }
    }
    return files;
  }

  fs::path LogFileFor(const std::string& severity) const {
    const std::string suffix = "." + severity + ".log";
    for (const auto& entry : fs::directory_iterator(log_dir_)) {
      if (!entry.is_regular_file() || entry.is_symlink())
        continue;
      const std::string name = entry.path().filename().string();
      if (name.size() > suffix.size() &&
          name.compare(name.size() - suffix.size(), suffix.size(), suffix) ==
              0) {
        return entry.path();
      }
    }
    return {};
  }

  static std::string ReadFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
  }

  fs::path log_dir_;
};

TEST_F(LoggingTest, WritesSeverityThresholdFilesAndLinks) {
  EXPECT_TRUE(LogFiles().empty());
  for (const char* severity : {"INFO", "WARNING", "ERROR", "FATAL"}) {
    EXPECT_FALSE(
        fs::exists(log_dir_ / ("rime.logging.test." + std::string(severity))));
  }

  LOG(INFO) << "info-message";
  ASSERT_FALSE(LogFileFor("INFO").empty());
  EXPECT_TRUE(LogFileFor("WARNING").empty());
  EXPECT_TRUE(LogFileFor("ERROR").empty());
  EXPECT_TRUE(LogFileFor("FATAL").empty());
  EXPECT_TRUE(fs::exists(log_dir_ / "rime.logging.test.INFO"));
  EXPECT_FALSE(fs::exists(log_dir_ / "rime.logging.test.WARNING"));
  EXPECT_FALSE(fs::exists(log_dir_ / "rime.logging.test.ERROR"));
  EXPECT_FALSE(fs::exists(log_dir_ / "rime.logging.test.FATAL"));

  LOG(WARNING) << "warning-message";
  LOG(ERROR) << "error-message";
  rime::ShutdownLogging();

  const auto files = LogFiles();
  ASSERT_EQ(3u, files.size()) << "expected INFO, WARNING and ERROR log files";

  const auto info_file = LogFileFor("INFO");
  const auto warning_file = LogFileFor("WARNING");
  const auto error_file = LogFileFor("ERROR");
  const auto fatal_file = LogFileFor("FATAL");
  ASSERT_FALSE(info_file.empty());
  ASSERT_FALSE(warning_file.empty());
  ASSERT_FALSE(error_file.empty());
  EXPECT_TRUE(fatal_file.empty());

  const std::string info = ReadFile(info_file);
  const std::string warning = ReadFile(warning_file);
  const std::string error = ReadFile(error_file);

  // INFO receives every message.
  EXPECT_NE(std::string::npos, info.find("info-message"));
  EXPECT_NE(std::string::npos, info.find("warning-message"));
  EXPECT_NE(std::string::npos, info.find("error-message"));
  // WARNING receives WARNING and above.
  EXPECT_EQ(std::string::npos, warning.find("info-message"));
  EXPECT_NE(std::string::npos, warning.find("warning-message"));
  EXPECT_NE(std::string::npos, warning.find("error-message"));
  // ERROR receives ERROR and above.
  EXPECT_EQ(std::string::npos, error.find("info-message"));
  EXPECT_EQ(std::string::npos, error.find("warning-message"));
  EXPECT_NE(std::string::npos, error.find("error-message"));

  // Log lines:
  // [YYYY-MM-DD HH:MM:SS.mmm] [logger] [level] [source:line] message
  ASSERT_FALSE(info.empty());
  ASSERT_FALSE(warning.empty());
  ASSERT_FALSE(error.empty());
  EXPECT_EQ('[', info[0]);
  EXPECT_NE(std::string::npos,
            info.find("[rime.logging.test] [info] [logging_test.cc:"));
  EXPECT_NE(std::string::npos,
            warning.find("[rime.logging.test] [warning] [logging_test.cc:"));
  EXPECT_NE(std::string::npos,
            error.find("[rime.logging.test] [error] [logging_test.cc:"));
  EXPECT_NE(std::string::npos, info.find("] info-message"));

  for (const auto& file : files) {
    const std::string name = file.filename().string();
    EXPECT_EQ(0u, name.find("rime.logging.test."));
    EXPECT_EQ(".log", name.substr(name.size() - 4));
    // <app>.<YYYYmmdd-HHMMSS>.<pid>.<severity>.log
    const std::string timestamp_and_pid =
        name.substr(std::string("rime.logging.test.").size());
    EXPECT_EQ(8u, timestamp_and_pid.find('-'));
    EXPECT_EQ(15u, timestamp_and_pid.find('.'));
  }

#ifndef _WIN32
  for (const auto& file : files) {
    struct stat st = {};
    ASSERT_EQ(0, ::stat(file.c_str(), &st));
    EXPECT_EQ(0600, static_cast<int>(st.st_mode & 0777));
  }
#endif

  for (const char* severity : {"INFO", "WARNING", "ERROR"}) {
    const fs::path link =
        log_dir_ / ("rime.logging.test." + std::string(severity));
    ASSERT_TRUE(fs::exists(link));
    if (fs::is_symlink(link)) {
      EXPECT_EQ(LogFileFor(severity).filename(), fs::read_symlink(link));
    }
  }
  EXPECT_FALSE(fs::exists(log_dir_ / "rime.logging.test.FATAL"));
}

TEST_F(LoggingTest, FiltersSeveritiesBelowMinLevel) {
  rime::ShutdownLogging();
  rime::InitializeLogging("rime.logging.test", 2, log_dir_.string().c_str());
  LOG(INFO) << "filtered-info";
  LOG(WARNING) << "filtered-warning";
  LOG(ERROR) << "kept-error";
  rime::ShutdownLogging();

  for (const char* severity : {"INFO", "WARNING", "ERROR"}) {
    const auto file = LogFileFor(severity);
    ASSERT_FALSE(file.empty()) << severity;
    const std::string content = ReadFile(file);
    EXPECT_EQ(std::string::npos, content.find("filtered-info"));
    EXPECT_EQ(std::string::npos, content.find("filtered-warning"));
  }

  EXPECT_NE(std::string::npos, ReadFile(LogFileFor("INFO")).find("kept-error"));
  EXPECT_NE(std::string::npos,
            ReadFile(LogFileFor("WARNING")).find("kept-error"));
  EXPECT_NE(std::string::npos,
            ReadFile(LogFileFor("ERROR")).find("kept-error"));
  EXPECT_TRUE(LogFileFor("FATAL").empty());
}

TEST_F(LoggingTest, LogIfDoesNotEvaluateDisabledBranch) {
  bool evaluated = false;
  LOG_IF(INFO, false) << (evaluated = true);
  EXPECT_FALSE(evaluated);

  LOG_IF(INFO, true) << "log-if-message";
}

TEST_F(LoggingTest, LogEveryNEvaluatesOnSchedule) {
  for (int i = 0; i < 3; ++i) {
    LOG_EVERY_N(INFO, 2) << "every-n-message";
  }
  rime::ShutdownLogging();

  const std::string content = ReadFile(LogFileFor("INFO"));
  size_t count = 0;
  for (size_t pos = 0;
       (pos = content.find("every-n-message", pos)) != std::string::npos;
       ++pos) {
    ++count;
  }
  EXPECT_EQ(2u, count);
}

TEST_F(LoggingTest, VlogIsOffUntilEnabled) {
  EXPECT_FALSE(rime::VlogIsOn(1));
  VLOG(1) << "vlog-disabled";

  rime::SetVlogLevel(2);
  EXPECT_TRUE(rime::VlogIsOn(2));
  EXPECT_FALSE(rime::VlogIsOn(3));
  VLOG(2) << "vlog-enabled";
  rime::SetVlogLevel(0);
  EXPECT_FALSE(rime::VlogIsOn(1));

  rime::ShutdownLogging();
  const std::string content = ReadFile(LogFileFor("INFO"));
  EXPECT_EQ(std::string::npos, content.find("vlog-disabled"));
  EXPECT_NE(std::string::npos, content.find("vlog-enabled"));
}

TEST_F(LoggingTest, MirrorsErrorsToStderrWhenLoggingToFile) {
#if !GTEST_HAS_STREAM_REDIRECTION
  GTEST_SKIP() << "stderr redirection is not supported";
#elif defined(_WIN32)
  // The built-in sink writes to the Win32 stderr handle, which gtest's
  // CRT-level capture does not intercept; redirect the handle instead.
  const fs::path capture_path = log_dir_ / "captured-stderr.txt";
  std::string captured;
  {
    ScopedWin32Handle capture(
        ::CreateFileW(capture_path.wstring().c_str(), GENERIC_WRITE,
                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_NE(INVALID_HANDLE_VALUE, capture.get())
        << "failed to create stderr capture file";

    {
      ScopedStderrHandle redirect(capture.get());
      ASSERT_TRUE(redirect.replaced()) << "failed to redirect stderr";

      LOG(INFO) << "info-not-mirrored";
      LOG(ERROR) << "error-mirrored";
    }

    ::FlushFileBuffers(capture.get());
  }
  captured = ReadFile(capture_path);

  EXPECT_EQ(std::string::npos, captured.find("info-not-mirrored"));
  EXPECT_NE(std::string::npos, captured.find("error-mirrored"));
#else
  testing::internal::CaptureStderr();
  LOG(INFO) << "info-not-mirrored";
  LOG(ERROR) << "error-mirrored";
  const std::string captured = testing::internal::GetCapturedStderr();

#ifdef RIME_ALSO_LOG_TO_STDERR
  // every message is mirrored, not only errors
  EXPECT_NE(std::string::npos, captured.find("info-not-mirrored"));
#else
  EXPECT_EQ(std::string::npos, captured.find("info-not-mirrored"));
#endif
  EXPECT_NE(std::string::npos, captured.find("error-mirrored"));
#endif
}

TEST_F(LoggingTest, EmptyLogDirLogsToStderr) {
  rime::ShutdownLogging();
  rime::InitializeLogging("rime.logging.test", 0, "");
  EXPECT_TRUE(rime::IsLogToStderr());
  EXPECT_TRUE(rime::GetLoggingDirectories().empty());
  rime::ShutdownLogging();
}

TEST_F(LoggingTest, NullLogDirReportsCandidates) {
  rime::ShutdownLogging();
  rime::InitializeLogging("rime.logging.test", 0, nullptr);
  EXPECT_FALSE(rime::GetLoggingDirectories().empty());
  rime::ShutdownLogging();
}

TEST_F(LoggingTest, CustomSinkReceivesRecordsAndReplacesBuiltInBackend) {
  const fs::path facade_dir =
      fs::temp_directory_path() /
      ("rime-facade-test-" + std::to_string(ProcessId()));
  std::error_code ec;
  fs::remove_all(facade_dir, ec);

  rime::ShutdownLogging();
  auto sink = std::make_shared<CollectingSink>();
  rime::SetLogSink(sink);
  EXPECT_EQ(sink.get(), rime::GetLogSink().get());

  rime::InitializeLogging("rime.facade.test", 0, facade_dir.string().c_str());
  // A sink installed first means the built-in file backend stays untouched.
  EXPECT_FALSE(rime::IsLogToStderr());
  EXPECT_TRUE(rime::GetLoggingDirectories().empty());
  EXPECT_FALSE(fs::exists(facade_dir));

  LOG(INFO) << "custom-info";
  LOG(WARNING) << "custom-warning";
  ASSERT_EQ(2u, sink->messages().size());
  EXPECT_EQ("custom-info", sink->messages()[0]);
  EXPECT_EQ("custom-warning", sink->messages()[1]);
  EXPECT_EQ(rime::LogSeverity::Info, sink->severities()[0]);
  EXPECT_EQ(rime::LogSeverity::Warning, sink->severities()[1]);

  rime::ShutdownLogging();
  EXPECT_EQ(nullptr, rime::GetLogSink());
  rime::SetLogSink(nullptr);
  rime::InitializeLogging("rime.logging.test", 0, log_dir_.string().c_str());
  fs::remove_all(facade_dir, ec);
}

TEST_F(LoggingTest, SetLogSinkNullRestoresBuiltInBackend) {
  auto sink = std::make_shared<CollectingSink>();
  rime::SetLogSink(sink);
  LOG(INFO) << "custom-only";
  ASSERT_EQ(1u, sink->messages().size());

  rime::SetLogSink(nullptr);
  EXPECT_NE(sink.get(), rime::GetLogSink().get());
  LOG(INFO) << "built-in-again";

  rime::ShutdownLogging();
  const std::string info = ReadFile(LogFileFor("INFO"));
  EXPECT_EQ(std::string::npos, info.find("custom-only"));
  EXPECT_NE(std::string::npos, info.find("built-in-again"));
}

TEST_F(LoggingTest, CLogHandlerReceivesRecords) {
  CLogRecords records;
  RimeSetLogHandler(&CollectCLogRecord, &records);
  EXPECT_NE(nullptr, rime::GetLogSink());

  LOG(WARNING) << "c-warning";
  LOG(ERROR) << "c-error";
  RimeSetLogHandler(nullptr, nullptr);

  ASSERT_EQ(2u, records.messages.size());
  EXPECT_EQ(static_cast<int>(RIME_LOG_WARNING), records.levels[0]);
  EXPECT_EQ(static_cast<int>(RIME_LOG_ERROR), records.levels[1]);
  EXPECT_EQ("c-warning", records.messages[0]);
  EXPECT_EQ("c-error", records.messages[1]);
}

TEST_F(LoggingTest, AbortOnFatalCanBeDisabled) {
  rime::SetAbortOnFatal(false);
  EXPECT_FALSE(rime::IsAbortOnFatal());
  LOG(FATAL) << "fatal-without-abort";
  rime::SetAbortOnFatal(true);
  EXPECT_TRUE(rime::IsAbortOnFatal());

  const std::string fatal_content = ReadFile(LogFileFor("FATAL"));
  EXPECT_NE(std::string::npos, fatal_content.find("fatal-without-abort"));
}

#if GTEST_HAS_DEATH_TEST && !defined(_WIN32)
TEST_F(LoggingTest, FatalFlushesAndAborts) {
  EXPECT_DEATH(LOG(FATAL) << "fatal-message", "fatal-message");

  const std::string fatal_content = ReadFile(LogFileFor("FATAL"));
  const std::string error_content = ReadFile(LogFileFor("ERROR"));
  const std::string warning_content = ReadFile(LogFileFor("WARNING"));
  const std::string info_content = ReadFile(LogFileFor("INFO"));
  EXPECT_NE(std::string::npos, fatal_content.find("fatal-message"));
  EXPECT_NE(std::string::npos, error_content.find("fatal-message"));
  EXPECT_NE(std::string::npos, warning_content.find("fatal-message"));
  EXPECT_NE(std::string::npos, info_content.find("fatal-message"));
}
#endif

}  // namespace

#endif  // RIME_ENABLE_LOGGING
