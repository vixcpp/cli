#ifndef VIX_CLI_UTIL_OPERATION_PROGRESS_HPP
#define VIX_CLI_UTIL_OPERATION_PROGRESS_HPP

#include <vix/cli/Style.hpp>
#include <vix/cli/util/Ui.hpp>
#include <vix/engine/Event.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#ifdef _WIN32
#include <io.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace vix::cli::util
{
  // Presentation only. Task events come from Engine; elapsed time uses a
  // monotonic clock and never represents a completion prediction.
  class OperationProgress
  {
    using Clock = std::chrono::steady_clock;
    struct Activity
    {
      Clock::time_point started;
      Clock::time_point ended;
      std::size_t running{0};
      bool announced{false};
      bool printed{false};
      bool completed{false};
    };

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

    ~OperationProgress() { finish(); }
    OperationProgress(const OperationProgress &) = delete;
    OperationProgress &operator=(const OperationProgress &) = delete;

    void finish()
    {
      {
        std::lock_guard lock(mutex_);
        if (stopped_) return;
        stopped_ = true;
      }
      changed_.notify_all();
      if (worker_.joinable()) worker_.join();
      std::lock_guard lock(mutex_);
      clear_live_locked();
      if (!enabled_) return;
      for (const auto &label : order_) print_completed_locked(label);
      if (order_.empty() && genericAnnounced_)
      {
        const auto now = Clock::now();
        std::string summary = operation_ + " " + duration(started_, now);
        if (bytes_)
        {
          summary += " " + std::to_string(bytes_) + " bytes";
          const auto elapsed = std::chrono::duration<double>(now - started_).count();
          if (elapsed > 0) summary += " " + std::to_string(
            static_cast<std::size_t>(static_cast<double>(bytes_) / elapsed)) + " B/s";
        }
        style::message(out_, style::MessageKind::progress, summary);
      }
      out_.flush();
    }

    void set_total(std::size_t) {} // Existing operation hooks may still supply a plan total.

    void set_phase(std::string operation, std::size_t, std::string)
    {
      std::lock_guard lock(mutex_);
      clear_live_locked();
      for (const auto &label : order_) print_completed_locked(label);
      operation_ = std::move(operation);
      started_ = Clock::now();
      genericAnnounced_ = false;
      changed_.notify_all();
    }

    void observe(const vix::engine::Event &event)
    {
      if (!enabled_) return;
      std::lock_guard lock(mutex_);
      if (stopped_) return;
      const auto now = Clock::now();
      if (event.kind == vix::engine::EventKind::TaskStarted)
      {
        const auto label = activity_label(event.taskId);
        if (label.empty()) return;
        if (label.starts_with("Linking "))
          print_completed_locked("Compiling " + label.substr(8));
        auto [it, inserted] = activities_.try_emplace(label);
        if (inserted)
        {
          it->second.started = now;
          order_.push_back(label);
        }
        ++it->second.running;
        taskLabels_[event.taskId] = label;
      }
      else if (event.kind == vix::engine::EventKind::TaskFinished)
      {
        const auto task = taskLabels_.find(event.taskId);
        if (task == taskLabels_.end()) return;
        auto &activity = activities_.at(task->second);
        if (activity.running > 0) --activity.running;
        activity.ended = now;
        activity.completed = true;
        if (activity.running == 0 && !task->second.starts_with("Compiling "))
          print_completed_locked(task->second);
        taskLabels_.erase(task);
      }
      changed_.notify_all();
    }

    void transferred(std::size_t bytes)
    {
      std::lock_guard lock(mutex_);
      bytes_ = bytes > std::numeric_limits<std::size_t>::max() - bytes_ ?
        std::numeric_limits<std::size_t>::max() : bytes_ + bytes;
      changed_.notify_all();
    }

  private:
    static std::string activity_label(const std::string &id)
    {
      if (id.starts_with("compile:"))
      {
        const auto end = id.find(':', 8);
        return "Compiling " + id.substr(8, end == std::string::npos ? end : end - 8);
      }
      if (id.starts_with("link:")) return "Linking " + id.substr(5);
      if (id.starts_with("test:")) return "Testing " + id.substr(5);
      return {};
    }

    static std::string duration(Clock::time_point from, Clock::time_point to)
    {
      std::ostringstream value;
      value << std::fixed << std::setprecision(2)
            << std::max(0.0, std::chrono::duration<double>(to - from).count()) << 's';
      return value.str();
    }

    std::string active_label_locked() const
    {
      for (auto it = order_.rbegin(); it != order_.rend(); ++it)
        if (activities_.at(*it).running) return *it;
      return operation_;
    }

    std::string live_text_locked(Clock::time_point now) const
    {
      const auto label = active_label_locked();
      const auto activity = activities_.find(label);
      const auto from = activity == activities_.end() ? started_ : activity->second.started;
      std::string suffix = duration(from, now);
      if (bytes_ && activity == activities_.end())
        suffix += " " + std::to_string(bytes_) + " bytes";
      std::string name = label;
#ifndef _WIN32
      if (interactive_)
      {
        winsize size{};
        const int fd = &out_ == &std::cout ? STDOUT_FILENO : STDERR_FILENO;
        const std::size_t width = ::ioctl(fd, TIOCGWINSZ, &size) == 0 && size.ws_col ? size.ws_col : 80;
        if (width <= suffix.size() + 1)
          return suffix.substr(0, width > 1 ? width - 1 : 0);
        const auto available = width > suffix.size() + 2 ? width - suffix.size() - 2 : 0;
        if (name.size() > available)
          name = available > 3 ? name.substr(0, available - 3) + "..." : name.substr(0, available);
      }
#endif
      return name.empty() ? suffix : name + " " + suffix;
    }

    void clear_live_locked()
    {
      if (interactive_ && liveDisplayed_)
      {
        out_ << "\r\033[2K" << std::flush;
        liveDisplayed_ = false;
      }
    }

    void print_completed_locked(const std::string &label)
    {
      const auto found = activities_.find(label);
      if (found == activities_.end()) return;
      auto &activity = found->second;
      if (activity.printed || !activity.completed || activity.running) return;
      clear_live_locked();
      style::message(out_, style::MessageKind::progress,
                     label + " " + duration(activity.started, activity.ended));
      activity.printed = true;
    }

    void refresh_loop()
    {
      using namespace std::chrono;
      std::unique_lock lock(mutex_);
      while (!stopped_)
      {
        changed_.wait_for(lock, milliseconds(250));
        if (stopped_) break;
        const auto now = Clock::now();
        if (now - started_ < milliseconds(350)) continue;
        const auto label = active_label_locked();
        const auto activity = activities_.find(label);
        if (activity != activities_.end() && now - activity->second.started < milliseconds(350)) continue;
        if (interactive_)
        {
          if (now - lastDisplay_ < milliseconds(250)) continue;
          out_ << "\r\033[2K" << live_text_locked(now) << std::flush;
          liveDisplayed_ = true;
          if (activity == activities_.end()) genericAnnounced_ = true;
          lastDisplay_ = now;
        }
        else if (activity != activities_.end() && !activity->second.announced)
        {
          style::message(out_, style::MessageKind::progress, label + "...");
          activity->second.announced = true;
        }
        else if (activity == activities_.end() && !genericAnnounced_)
        {
          style::message(out_, style::MessageKind::progress, operation_ + "...");
          genericAnnounced_ = true;
        }
      }
    }

    std::string operation_;
    std::ostream &out_;
    bool enabled_{false};
    bool interactive_{false};
    bool liveDisplayed_{false};
    bool genericAnnounced_{false};
    bool stopped_{false};
    std::size_t bytes_{0};
    Clock::time_point started_{Clock::now()};
    Clock::time_point lastDisplay_{};
    std::map<std::string, Activity> activities_;
    std::unordered_map<std::string, std::string> taskLabels_;
    std::vector<std::string> order_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::thread worker_;
  };
}

#endif
