# Logging

librime formats its log records itself and hands them to a log facade, so it
does not depend on a particular logging library.  Hosts and plugins can route
librime's records into their own logging system instead of consuming the files
that librime writes by default.

## Built-in backend

With no custom sink installed, `InitializeLogging()` writes glog-style files,
one per severity:

```
<app>.<YYYYmmdd-HHMMSS>.<pid>.INFO.log
<app>.<YYYYmmdd-HHMMSS>.<pid>.WARNING.log
<app>.<YYYYmmdd-HHMMSS>.<pid>.ERROR.log
<app>.<YYYYmmdd-HHMMSS>.<pid>.FATAL.log
```

The current file of each severity is linked as `<app>.INFO`, `<app>.WARNING`,
`<app>.ERROR` and `<app>.FATAL`.  A file and its link are created the first time
a message of that severity is logged, so a severity that is never used leaves no
file behind.  As in glog, a message is written to its own severity file and to
every lower-severity file.

## Routing records to a host logging system

In C:

```c
static void on_rime_log(void* user_data, RimeLogLevel level,
                        const char* file, int line, const char* message) {
  my_logger_write(user_data, level, file, line, message);
}

RimeSetLogHandler(on_rime_log, my_context);
```

Passing `NULL` to `RimeSetLogHandler()` restores the built-in backend.  The
handler may be called from any thread.

C++ plugins built against the private headers can implement `rime::LogSink` and
call `rime::SetLogSink()` for the same effect; `rime::SetLogSink(nullptr)`
restores the built-in sink and `rime::GetLogSink()` returns the active one.

A FATAL record is flushed and then aborts the process, preserving the semantics
of `CHECK()` and `LOG(FATAL)`; a sink does not terminate the process itself.

When librime is built with `ENABLE_LOGGING=OFF`, these functions remain
available and do nothing.

## Android

On Android the built-in sink also writes every record to logcat.  Only the
message text is passed to `__android_log_write()`: the severity becomes the
logcat priority, the application name becomes the tag, and logcat adds the
timestamp, pid and thread itself.  What is printed is therefore controlled by
logcat, not by librime:

```
adb logcat -v threadtime -s rime.test:V     # logcat's own fields
adb logcat -s rime.test:W                   # WARNING and above only
```

`__android_log_write()` lives in `liblog`; the CMake build links `log`
automatically, so a frontend that builds librime in-tree needs nothing extra.
A frontend that links a prebuilt `librime.a` must add `log` to its own link
line, after the archive:

```cmake
target_link_libraries(my_jni_lib rime log)
```
