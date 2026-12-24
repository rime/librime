#ifndef RIME_FS_H_
#define RIME_FS_H_

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

namespace rime {
namespace filesystem {

// Configuration build metadata is local to its filesystem. Preserve its native
// clock ticks without converting to Unix seconds or overflowing a nanosecond
// count (e.g. Windows uses a different epoch). The prefix invalidates old
// integer-second metadata once, and the period distinguishes clock formats.
inline constexpr char kMissingFileTimestamp[] = "missing";

inline std::string file_timestamp(std::filesystem::file_time_type time) {
  using duration = std::filesystem::file_time_type::duration;
  using period = duration::period;
  const auto elapsed = time.time_since_epoch();
  // libc++ can use a 128-bit representation for file clock ticks. Split into
  // whole seconds and the bounded native-tick remainder before formatting,
  // preserving precision without narrowing the full elapsed tick count.
  const auto seconds =
      std::chrono::duration_cast<std::chrono::seconds>(elapsed);
  const auto remainder =
      elapsed - std::chrono::duration_cast<duration>(seconds);
  return "file-time-v1:" + std::to_string(period::num) + "/" +
         std::to_string(period::den) + ":" + std::to_string(seconds.count()) +
         ":" + std::to_string(static_cast<std::intmax_t>(remainder.count()));
}

template <typename TP>
inline std::time_t to_time_t(TP tp) {
  using namespace std::chrono;
  auto sctp = time_point_cast<system_clock::duration>(tp - TP::clock::now() +
                                                      system_clock::now());
  return system_clock::to_time_t(sctp);
}

}  // namespace filesystem
}  // namespace rime

#endif  // RIME_FS_H_