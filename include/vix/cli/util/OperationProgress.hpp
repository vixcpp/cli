#ifndef VIX_CLI_UTIL_OPERATION_PROGRESS_HPP
#define VIX_CLI_UTIL_OPERATION_PROGRESS_HPP

#include <vix/cli/Style.hpp>
#include <vix/cli/util/Ui.hpp>
#include <vix/engine/Event.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <iostream>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace vix::cli::util
{
  // Command-owned presentation only. The Engine remains the authority for task
  // selection and completion; a task percentage is never a time estimate.
  class OperationProgress
  {
  public:
    explicit OperationProgress(std::string operation, std::ostream &out = std::cerr,
                               bool quiet = false, bool verbose = false)
      : operation_(std::move(operation)), out_(out),
        enabled_(!quiet_progress && !verbose_progress && !quiet && !verbose),
        interactive_([&out]
        {
#ifdef _WIN32
          return &out == &std::cout ? _isatty(_fileno(stdout)) != 0 :
            (&out == &std::cerr && _isatty(_fileno(stderr)) != 0);
#else
          return &out == &std::cout ? ::isatty(STDOUT_FILENO) != 0 :
            (&out == &std::cerr && ::isatty(STDERR_FILENO) != 0);
#endif
        }())
    {
      if (enabled_) worker_ = std::thread([this] { refresh_loop(); });
    }

    ~OperationProgress()
    { finish(); }

    void finish()
    {
      {
        std::lock_guard lock(mutex_);
        if (stopped_) return;
        stopped_ = true;
      }
      changed_.notify_all();
      if (worker_.joinable()) worker_.join();
      if (interactive_ && displayed_) out_ << "\r\033[2K" << std::flush;
    }

    OperationProgress(const OperationProgress &) = delete;
    OperationProgress &operator=(const OperationProgress &) = delete;

    void set_total(std::size_t total)
    {
      std::lock_guard lock(mutex_);
      total_ = total;
      completed_ = 0;
      lastReportedCompleted_ = 0;
      changed_.notify_all();
    }

    void set_phase(std::string operation, std::size_t total, std::string units)
    {
      std::lock_guard lock(mutex_);
      operation_ = std::move(operation);
      total_ = total;
      completed_ = 0;
      lastReportedCompleted_ = 0;
      units_ = std::move(units);
      changed_.notify_all();
    }

    void observe(const vix::engine::Event &event)
    {
      std::lock_guard lock(mutex_);
      if (event.kind == vix::engine::EventKind::TaskStarted)
      {
        const auto &id = event.taskId;
        if (id.starts_with("compile:"))
        {
          const auto end = id.find(':', 8);
          operation_ = "Compiling " + id.substr(8,
              end == std::string::npos ? std::string::npos : end - 8);
        }
        else if (id.starts_with("link:")) operation_ = "Linking " + id.substr(5);
        else if (id.starts_with("test:")) operation_ = "Testing " + id.substr(5);
        if (enabled_ && !interactive_ &&
            (id.starts_with("compile:") || id.starts_with("link:")))
          style::message(out_, style::MessageKind::progress, operation_);
      }
      else if (event.kind == vix::engine::EventKind::TaskFinished)
      {
        ++completed_;
        const auto checkpoint = std::max<std::size_t>(1, (total_ + 9) / 10);
        if (enabled_ && !interactive_ && displayed_ && total_ > 0 &&
            (completed_ >= total_ || completed_ - lastReportedCompleted_ >= checkpoint))
        {
          style::message(out_, style::MessageKind::progress, line_locked());
          lastReportedCompleted_ = completed_;
        }
      }
      changed_.notify_all();
    }

    void transferred(std::size_t bytes)
    {
      std::lock_guard lock(mutex_);
      bytes_ = bytes > std::numeric_limits<std::size_t>::max() - bytes_ ?
        std::numeric_limits<std::size_t>::max() : bytes_ + bytes;
      const auto now = std::chrono::steady_clock::now();
      if (enabled_ && !interactive_ && displayed_ &&
          (bytes_ - lastReportedBytes_ >= 1024 * 1024 ||
           now - lastDisplay_ >= std::chrono::seconds(2)))
      {
        style::message(out_, style::MessageKind::progress, line_locked());
        lastReportedBytes_ = bytes_;
        lastDisplay_ = now;
      }
      changed_.notify_all();
    }

  private:
    std::string line_locked() const
    {
      const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::steady_clock::now() - started_).count();
      std::string line = operation_;
      if (total_ > 0)
        line += " " + std::to_string(completed_) + "/" + std::to_string(total_) +
          " " + units_ + " (" + std::to_string(std::min(completed_, total_) * 100 / total_) + "% of " + units_ + ")";
      else line += " ...";
      line += " " + std::to_string(elapsed) + "s";
      if (bytes_ > 0)
      {
        line += " " + std::to_string(bytes_) + " bytes";
        if (elapsed > 0) line += " " + std::to_string(bytes_ / static_cast<std::size_t>(elapsed)) + " B/s";
      }
      return line;
    }

    void refresh_loop()
    {
      using namespace std::chrono;
      std::unique_lock lock(mutex_);
      while (!stopped_)
      {
        changed_.wait_for(lock, milliseconds(250));
        if (stopped_) break;
        const auto now = steady_clock::now();
        if (now - started_ < milliseconds(350)) continue;
        if (interactive_ && displayed_ && now - lastDisplay_ < milliseconds(250)) continue;
        if (!interactive_ && displayed_) continue;
        const auto line = line_locked();
        if (interactive_) out_ << "\r\033[2K" << line << std::flush;
        else style::message(out_, style::MessageKind::progress, line);
        displayed_ = true;
        lastDisplay_ = now;
      }
    }

    std::string operation_;
    std::string units_{"tasks"};
    std::ostream &out_;
    bool enabled_{false};
    bool interactive_{false};
    bool displayed_{false};
    bool stopped_{false};
    std::size_t total_{0};
    std::size_t completed_{0};
    std::size_t bytes_{0};
    std::size_t lastReportedBytes_{0};
    std::size_t lastReportedCompleted_{0};
    std::chrono::steady_clock::time_point started_{std::chrono::steady_clock::now()};
    std::chrono::steady_clock::time_point lastDisplay_{};
    std::mutex mutex_;
    std::condition_variable changed_;
    std::thread worker_;
  };
}

#endif
