//
// Copyright RIME Developers
// Distributed under the BSD License
//
#ifndef RIME_COOLDOWN_H_
#define RIME_COOLDOWN_H_

#include <chrono>
#include <optional>

namespace rime {

// A period of time that begins at Start(), during which active() is true.
// Starting again while active begins a new full period.
//
// Not thread-safe. Clock can be replaced in tests.
template <class Clock>
class BasicCooldown {
 public:
  using Duration = std::chrono::milliseconds;

  explicit BasicCooldown(Duration duration) : duration_(duration) {}

  void Start() { started_at_ = Clock::now(); }
  // Ends the period early.
  void Cancel() { started_at_.reset(); }

  bool active() const {
    return started_at_ && Clock::now() - *started_at_ < duration_;
  }

  // Also applies to a period in progress.
  void set_duration(Duration duration) { duration_ = duration; }

 private:
  Duration duration_;
  std::optional<typename Clock::time_point> started_at_;
};

// Cooldown with monotonic clock
using Cooldown = BasicCooldown<std::chrono::steady_clock>;

}  // namespace rime

#endif  // RIME_COOLDOWN_H_
