//
// Copyright RIME Developers
// Distributed under the BSD License
//
// rime_bench: replay key sequences through a deployed schema and report
// per-keystroke latency and peak memory.
//
// Each key goes through RimeProcessKey and RimeGetContext, the pair a
// frontend runs to render the candidate window, and the pair is timed.
// Deployment and schema selection are reported separately.
//
//   rime_bench --schema luna_pinyin
//   rime_bench --schema rime_frost --shared DIR --user DIR
//              --corpus FILE --warmup 1 --repeat 10 --json out.json
//
// Without --corpus a built-in list of common sequences is used.
//
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <rime_api.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <psapi.h>
#else
#include <sys/resource.h>
#endif

#if defined(__GLIBC__)
#include <malloc.h>
#define RIME_BENCH_HAVE_MALLOC_TRIM 1
#endif

#if __has_include(<valgrind/callgrind.h>)
#include <valgrind/callgrind.h>
#define RIME_BENCH_HAVE_CALLGRIND 1
#endif

namespace {

using Clock = std::chrono::steady_clock;

// Buckets by the number of keys typed so far, i.e. the input length at that
// keystroke. The corpus may mix syllables and abbreviations, so this measures
// input length, not syllable count.
constexpr int kNumBuckets = 5;
const char* const kBucketNames[kNumBuckets] = {
    "1-2 keys", "3-4 keys", "5-7 keys", "8-11 keys", "12+ keys"};

const char* const kDefaultCorpus[] = {
    "a",
    "e",
    "ni",
    "wo",
    "de",
    "shi",
    "xiang",
    "huijia",
    "nihao",
    "zhongguo",
    "weishenme",
    "jintian",
    "mingtian",
    "pengyou",
    "shijian",
    "diannao",
    "yinhang",
    "nh",
    "wm",
    "jttq",
    "bjdx",
    "zy",
    "qsj",
    "lengjingxialai",
    "jintiantianqizhenbucuo",
    "womenyiqiquchifanba",
    "zhonghuarenmingongheguo",
    "wangluoanquanjishu",
    "daxianshentong",
};

struct Options {
  std::string shared_dir = ".";
  std::string user_dir = ".";
  std::string schema;
  std::string corpus_path;
  std::string json_path;
  int warmup = 1;
  int repeat = 5;
  bool with_context = true;
  bool maintenance = true;
  bool callgrind = false;
};

struct Timings {
  double maintenance_ms = 0.0;
  double select_schema_ms = 0.0;
  double cold_first_key_us = 0.0;
  double measured_s = 0.0;
};

struct LatencyStats {
  std::vector<double> all;
  std::vector<double> by_length[kNumBuckets];
  size_t unhandled_keys = 0;
  size_t total_candidates = 0;
  size_t max_candidates = 0;

  void Record(int bucket, double micros, size_t candidates) {
    all.push_back(micros);
    by_length[bucket].push_back(micros);
    total_candidates += candidates;
    max_candidates = std::max(max_candidates, candidates);
  }

  void Sort() {
    std::sort(all.begin(), all.end());
    for (auto& bucket : by_length)
      std::sort(bucket.begin(), bucket.end());
  }
};

int BucketFor(size_t length) {
  if (length <= 2)
    return 0;
  if (length <= 4)
    return 1;
  if (length <= 7)
    return 2;
  if (length <= 11)
    return 3;
  return 4;
}

double Micros(Clock::time_point start, Clock::time_point end) {
  return std::chrono::duration<double, std::micro>(end - start).count();
}

double Percentile(const std::vector<double>& sorted, double p) {
  if (sorted.empty())
    return 0.0;
  const double rank = p / 100.0 * (static_cast<double>(sorted.size()) - 1);
  const size_t lo = static_cast<size_t>(rank);
  const size_t hi = std::min(lo + 1, sorted.size() - 1);
  const double frac = rank - static_cast<double>(lo);
  return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

double Mean(const std::vector<double>& values) {
  double sum = 0.0;
  for (double value : values)
    sum += value;
  return values.empty() ? 0.0 : sum / static_cast<double>(values.size());
}

void ReportLatency(const char* label, const std::vector<double>& sorted) {
  if (sorted.empty()) {
    std::printf("%-10s (no samples)\n", label);
    return;
  }
  std::printf(
      "%-10s n=%-7zu mean=%8.1f  p50=%8.1f  p90=%8.1f  p95=%8.1f  "
      "p99=%8.1f  max=%9.1f  (us)\n",
      label, sorted.size(), Mean(sorted), Percentile(sorted, 50),
      Percentile(sorted, 90), Percentile(sorted, 95), Percentile(sorted, 99),
      sorted.back());
}

#if defined(__linux__)
size_t ReadProcStatus(const char* field) {
  std::ifstream in("/proc/self/status");
  std::string line;
  const size_t field_size = std::strlen(field);
  while (std::getline(in, line)) {
    if (line.compare(0, field_size, field) == 0)
      return static_cast<size_t>(
          std::strtoul(line.c_str() + field_size, nullptr, 10));
  }
  return 0;
}
#endif

size_t PeakRssKb() {
#if defined(__linux__)
  // VmHWM, unlike getrusage's ru_maxrss, can be reset via clear_refs.
  return ReadProcStatus("VmHWM:");
#elif defined(_WIN32)
  PROCESS_MEMORY_COUNTERS counters = {};
  if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
    return 0;
  return static_cast<size_t>(counters.PeakWorkingSetSize) / 1024;
#else
  struct rusage usage = {};
  if (getrusage(RUSAGE_SELF, &usage) != 0)
    return 0;
#if defined(__APPLE__)
  return static_cast<size_t>(usage.ru_maxrss) / 1024;  // bytes
#else
  return static_cast<size_t>(usage.ru_maxrss);  // kilobytes
#endif
#endif
}

void ResetPeakRss() {
#if defined(__linux__)
  // Writing 5 to clear_refs drops the VmHWM samples taken during deployment.
  std::ofstream clear_refs("/proc/self/clear_refs");
  clear_refs << "5";
#endif
}

void ReleaseFreeMemory() {
#if defined(RIME_BENCH_HAVE_MALLOC_TRIM)
  // Deployment may run in this process; hand its freed arenas back to the OS
  // so they do not inflate the session numbers.
  malloc_trim(0);
#endif
}

std::vector<std::string> LoadCorpus(const std::string& path) {
  if (path.empty()) {
    return std::vector<std::string>(std::begin(kDefaultCorpus),
                                    std::end(kDefaultCorpus));
  }
  std::vector<std::string> sequences;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
      line.pop_back();
    if (!line.empty() && line[0] != '#')
      sequences.push_back(line);
  }
  return sequences;
}

void PrintUsage() {
  std::printf(
      "usage: rime_bench --schema ID [options]\n"
      "\n"
      "  --shared DIR      shared data directory (default: .)\n"
      "  --user DIR        user data directory (default: .)\n"
      "  --corpus FILE     key sequences, one per line\n"
      "  --warmup N        unmeasured runs before timing (default: 1)\n"
      "  --repeat N        measured runs (default: 5)\n"
      "  --json FILE       write the results as JSON\n"
      "  --no-context      time RimeProcessKey only, skip RimeGetContext\n"
      "  --no-maintenance  skip deployment\n"
      "  --callgrind       instrument only the timed loop (valgrind)\n");
}

bool ParseCount(const char* text, int* value) {
  char* end = nullptr;
  const long parsed = std::strtol(text, &end, 10);
  if (end == text || *end != '\0' || parsed < 0 || parsed > 1000000)
    return false;
  *value = static_cast<int>(parsed);
  return true;
}

bool ParseArgs(int argc, char** argv, Options* opts) {
  static const char* const kValueOptions[] = {"--shared", "--user", "--schema",
                                              "--corpus", "--json", "--warmup",
                                              "--repeat"};

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      PrintUsage();
      std::exit(0);
    }
    if (arg == "--no-context") {
      opts->with_context = false;
      continue;
    }
    if (arg == "--no-maintenance") {
      opts->maintenance = false;
      continue;
    }
    if (arg == "--callgrind") {
      opts->callgrind = true;
      continue;
    }
    const bool takes_value =
        std::any_of(std::begin(kValueOptions), std::end(kValueOptions),
                    [&arg](const char* name) { return arg == name; });
    if (!takes_value) {
      std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
      return false;
    }
    if (i + 1 >= argc) {
      std::fprintf(stderr, "%s requires a value\n", arg.c_str());
      return false;
    }
    const char* value = argv[++i];
    if (arg == "--shared") {
      opts->shared_dir = value;
    } else if (arg == "--user") {
      opts->user_dir = value;
    } else if (arg == "--schema") {
      opts->schema = value;
    } else if (arg == "--corpus") {
      opts->corpus_path = value;
    } else if (arg == "--json") {
      opts->json_path = value;
    } else if (arg == "--warmup" && !ParseCount(value, &opts->warmup)) {
      std::fprintf(stderr, "invalid --warmup: %s\n", value);
      return false;
    } else if (arg == "--repeat" && !ParseCount(value, &opts->repeat)) {
      std::fprintf(stderr, "invalid --repeat: %s\n", value);
      return false;
    }
  }
  if (opts->schema.empty()) {
    std::fprintf(stderr, "--schema is required\n");
    return false;
  }
  return true;
}

void RunCorpus(RimeApi* rime,
               RimeSessionId session,
               const std::vector<std::string>& corpus,
               bool with_context,
               LatencyStats* stats) {
  for (const auto& sequence : corpus) {
    rime->clear_composition(session);
    for (size_t i = 0; i < sequence.size(); ++i) {
      const int bucket = BucketFor(i + 1);
      const char key = sequence[i];
      const auto start = Clock::now();
      const Bool handled = rime->process_key(session, key, 0);
      size_t candidates = 0;
      if (with_context) {
        RIME_STRUCT(RimeContext, ctx);
        if (rime->get_context(session, &ctx))
          candidates = static_cast<size_t>(ctx.menu.num_candidates);
        rime->free_context(&ctx);
      }
      const auto end = Clock::now();
      if (!handled)
        ++stats->unhandled_keys;
      stats->Record(bucket, Micros(start, end), candidates);
    }
  }
}

double TimeColdKey(RimeApi* rime,
                   RimeSessionId session,
                   char key,
                   bool with_context) {
  rime->clear_composition(session);
  const auto start = Clock::now();
  rime->process_key(session, key, 0);
  if (with_context) {
    RIME_STRUCT(RimeContext, ctx);
    rime->get_context(session, &ctx);
    rime->free_context(&ctx);
  }
  const double micros = Micros(start, Clock::now());
  rime->clear_composition(session);
  return micros;
}

void PrintReport(const Options& opts,
                 size_t sequences,
                 size_t keys_per_run,
                 const Timings& timings,
                 const LatencyStats& stats) {
  std::printf("schema:            %s\n", opts.schema.c_str());
  std::printf("corpus:            %zu sequences, %zu keys/run\n", sequences,
              keys_per_run);
  std::printf("repeat:            %d (warmup %d)\n", opts.repeat, opts.warmup);
  std::printf("maintenance:       %.1f ms\n", timings.maintenance_ms);
  std::printf("select_schema:     %.1f ms\n", timings.select_schema_ms);
  std::printf("cold first key:    %.1f us\n", timings.cold_first_key_us);
  std::printf("measured:          %.3f s\n", timings.measured_s);
  std::printf("keys:              %zu\n", stats.all.size());
  std::printf("unhandled keys:    %zu\n", stats.unhandled_keys);
  std::printf("candidates:        page avg %.1f, max %zu\n",
              stats.all.empty() ? 0.0
                                : static_cast<double>(stats.total_candidates) /
                                      static_cast<double>(stats.all.size()),
              stats.max_candidates);
  std::printf("peak RSS:          %.1f MB\n",
              static_cast<double>(PeakRssKb()) / 1024.0);
  std::printf("\n");

  ReportLatency("all", stats.all);
  for (int i = 0; i < kNumBuckets; ++i)
    ReportLatency(kBucketNames[i], stats.by_length[i]);
}

void WriteJson(const std::string& path,
               const Options& opts,
               size_t sequences,
               const Timings& timings,
               const LatencyStats& stats) {
  std::ofstream out(path);
  if (!out) {
    std::fprintf(stderr, "failed to write %s\n", path.c_str());
    return;
  }
  out << "{\n";
  out << "  \"schema\": \"" << opts.schema << "\",\n";
  out << "  \"sequences\": " << sequences << ",\n";
  out << "  \"repeat\": " << opts.repeat << ",\n";
  out << "  \"keys\": " << stats.all.size() << ",\n";
  out << "  \"unhandled_keys\": " << stats.unhandled_keys << ",\n";
  out << "  \"maintenance_ms\": " << timings.maintenance_ms << ",\n";
  out << "  \"select_schema_ms\": " << timings.select_schema_ms << ",\n";
  out << "  \"cold_first_key_us\": " << timings.cold_first_key_us << ",\n";
  out << "  \"measured_s\": " << timings.measured_s << ",\n";
  out << "  \"peak_rss_mb\": " << static_cast<double>(PeakRssKb()) / 1024.0
      << ",\n";
  out << "  \"latency_us\": {\"mean\": " << Mean(stats.all)
      << ", \"p50\": " << Percentile(stats.all, 50)
      << ", \"p90\": " << Percentile(stats.all, 90)
      << ", \"p95\": " << Percentile(stats.all, 95)
      << ", \"p99\": " << Percentile(stats.all, 99)
      << ", \"max\": " << (stats.all.empty() ? 0.0 : stats.all.back()) << "}\n";
  out << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
  Options opts;
  if (!ParseArgs(argc, argv, &opts))
    return 2;

  const auto corpus = LoadCorpus(opts.corpus_path);
  if (corpus.empty()) {
    std::fprintf(stderr, "no key sequences in %s\n", opts.corpus_path.c_str());
    return 2;
  }

  RimeApi* rime = rime_get_api();

  RIME_STRUCT(RimeTraits, traits);
  traits.shared_data_dir = opts.shared_dir.c_str();
  traits.user_data_dir = opts.user_dir.c_str();
  traits.app_name = "rime.bench";
  rime->setup(&traits);
  rime->initialize(&traits);

  Timings timings;
  if (opts.maintenance) {
    const auto start = Clock::now();
    if (rime->start_maintenance(True))
      rime->join_maintenance_thread();
    timings.maintenance_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    ReleaseFreeMemory();
    ResetPeakRss();
  }

  const RimeSessionId session = rime->create_session();
  if (!session) {
    std::fprintf(stderr, "failed to create session\n");
    return 1;
  }

  const auto select_start = Clock::now();
  if (!rime->select_schema(session, opts.schema.c_str())) {
    std::fprintf(stderr, "failed to select schema: %s\n", opts.schema.c_str());
    return 1;
  }
  timings.select_schema_ms =
      std::chrono::duration<double, std::milli>(Clock::now() - select_start)
          .count();

  timings.cold_first_key_us =
      TimeColdKey(rime, session, corpus.front()[0], opts.with_context);

  LatencyStats warmup;
  for (int i = 0; i < opts.warmup; ++i)
    RunCorpus(rime, session, corpus, opts.with_context, &warmup);

  LatencyStats stats;
#ifdef RIME_BENCH_HAVE_CALLGRIND
  if (opts.callgrind)
    CALLGRIND_START_INSTRUMENTATION;
#endif
  const auto measured_start = Clock::now();
  for (int i = 0; i < opts.repeat; ++i)
    RunCorpus(rime, session, corpus, opts.with_context, &stats);
  timings.measured_s =
      std::chrono::duration<double>(Clock::now() - measured_start).count();
#ifdef RIME_BENCH_HAVE_CALLGRIND
  if (opts.callgrind)
    CALLGRIND_STOP_INSTRUMENTATION;
#endif

  rime->destroy_session(session);
  rime->finalize();

  stats.Sort();
  const size_t keys_per_run =
      opts.repeat > 0 ? stats.all.size() / static_cast<size_t>(opts.repeat) : 0;
  PrintReport(opts, corpus.size(), keys_per_run, timings, stats);
  if (!opts.json_path.empty())
    WriteJson(opts.json_path, opts, corpus.size(), timings, stats);
  return 0;
}
