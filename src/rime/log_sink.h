//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_LOG_SINK_H_
#define RIME_LOG_SINK_H_

#include <rime_api.h>

#include <memory>
#include <string>

// The log facade.  librime formats log messages itself and hands them to the
// active LogSink.  The sink interface uses only librime's own types, so hosts
// and plugins can route librime's log records into their own logging system
// without depending on the backend librime happens to use internally.
//
// A process with logging enabled uses the built-in sink by default, which
// writes the glog-style log files described in logging.h.  SetLogSink()
// replaces it; SetLogSink(nullptr) restores it.  The C API RimeSetLogHandler()
// offers the same capability to C and FFI hosts.
namespace rime {

enum class LogSeverity { Info, Warning, Error, Fatal };

// Implement this interface to receive librime's log records.  Log() is called
// from any thread.  Fatal messages are flushed and, unless disabled with
// SetAbortOnFatal(false), followed by abort() by the facade, so a sink does not
// need to terminate the process itself.
class LogSink {
 public:
  virtual ~LogSink() = default;

  virtual void Log(LogSeverity severity,
                   const char* file,
                   int line,
                   const std::string& message) = 0;

  // Called before the process aborts on a FATAL message, and by
  // ShutdownLogging().  The default implementation does nothing.
  virtual void Flush() {}
};

// Routes log records to |sink|.  Passing nullptr restores the built-in sink.
// The sink may be set before logging is initialized.
RIME_DLL void SetLogSink(std::shared_ptr<LogSink> sink);

// The sink currently receiving records, or nullptr when logging is compiled
// out or has not been initialized.
RIME_DLL std::shared_ptr<LogSink> GetLogSink();

// Whether a FATAL message terminates the process with abort().  Defaults to
// true, preserving CHECK()/LOG(FATAL) semantics.
RIME_DLL void SetAbortOnFatal(bool abort_on_fatal);
RIME_DLL bool IsAbortOnFatal();

}  // namespace rime

#endif  // RIME_LOG_SINK_H_
