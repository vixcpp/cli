#ifndef VIX_CLI_UTIL_OPERATION_PROGRESS_HPP
#define VIX_CLI_UTIL_OPERATION_PROGRESS_HPP

#include <vix/cli/Style.hpp>
#include <vix/cli/util/Ui.hpp>
#include <vix/engine/Event.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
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
      bool completed{false};
    };
  public:
    explicit OperationProgress(std::string operation, std::ostream &out = std::cerr,
                               bool quiet = false, bool verbose = false,
                               bool showInVerbose = false)
      : operation_(std::move(operation)), out_(out),
        enabled_(!quiet_progress && (!verbose_progress || showInVerbose) && !quiet && !verbose),
        interactive_([&out]
        {
#ifdef _WIN32
          return &out == &std::cout ? _isatty(_fileno(stdout)) != 0 :
            (&out == &std::cerr && _isatty(_fileno(stderr)) != 0);
#else
          return &out == &std::cout ? ::isatty(STDOUT_FILENO) != 0 :
            (&out == &std::cerr && ::isatty(STDERR_FILENO) != 0);
#endif
        }()),
        liveScreen_([this]
        {
#ifdef _WIN32
          return false;
#else
          const char *term = std::getenv("TERM");
          return interactive_ && term && std::string_view(term) != "dumb";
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
      if (!enabled_) return;
      if (screenActive_)
      {
        // A resized terminal may restore the main-screen cursor inside a
        // reflowed line. Start the permanent history on a fresh line.
        out_ << "\033[?1049l\n";
        out_.flush();
        screenActive_ = false;
      }
      for (const auto &line : history_)
        style::message(out_, style::MessageKind::progress, line);
      const auto now = Clock::now();
      for (const auto &label : order_)
      {
        const auto &activity = activities_.at(label);
        const auto ending = activity.completed ? activity.ended : now;
        style::message(out_, style::MessageKind::progress,
          label + " " + duration(activity.started, ending) +
          (activity.completed ? "" : " (incomplete)"));
      }
      if (order_.empty() && genericAnnounced_)
      {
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
      for (const auto &label : order_)
      {
        const auto &activity = activities_.at(label);
        if (activity.completed)
          history_.push_back(label + " " + duration(activity.started, activity.ended));
      }
      order_.clear();
      activities_.clear();
      taskLabels_.clear();
      operation_ = std::move(operation);
      started_ = Clock::now();
      genericAnnounced_ = false;
      lastHeartbeat_ = {};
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
        auto [it, inserted] = activities_.try_emplace(label);
        if (inserted)
        {
          it->second.started = now;
          order_.push_back(label);
        }
        it->second.completed = false;
        ++it->second.running;
        taskLabels_[event.taskId] = label;
      }
      else if (event.kind == vix::engine::EventKind::TaskFinished)
      {
        const auto task = taskLabels_.find(event.taskId);
        if (task == taskLabels_.end()) return;
        auto &activity = activities_.at(task->second);
        if (activity.running > 0) --activity.running;
        if (activity.running == 0)
        {
          activity.ended = now;
          activity.completed = true;
        }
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

    static std::string fit_live_line(const std::string &label,
                                     const std::string &elapsed,
                                     std::size_t columns)
    {
      // Preserve the measured timer even in a narrow terminal. The final
      // history restores the complete target identity.
      const auto available = columns > 1 ? columns - 1 : columns;
      if (available == 0) return {};
      if (label.size() + 1 + elapsed.size() <= available)
        return label + " " + elapsed;
      if (elapsed.size() + 1 >= available)
        return elapsed.substr(0, available);
      return label.substr(0, available - elapsed.size() - 1) + " " + elapsed;
    }

    // A live display on the main screen cannot retain a reliable cursor
    // anchor when a terminal reflows its scrollback. The alternate screen is
    // disposable: repaint from its origin after every resize, then restore
    // the untouched main screen and print the final chronological history.
    void render_live(Clock::time_point now)
    {
#ifndef _WIN32
      struct winsize size{};
      const int fd = &out_ == &std::cout ? STDOUT_FILENO : STDERR_FILENO;
      if (::ioctl(fd, TIOCGWINSZ, &size) != 0 || size.ws_row == 0 || size.ws_col == 0)
        return;
      if (!screenActive_)
      {
        out_ << "\033[?1049h";
        screenActive_ = true;
      }
      out_ << "\033[H\033[2J";
      std::vector<std::string> lines;
      const auto columns = static_cast<std::size_t>(size.ws_col);
      for (const auto &label : order_)
      {
        const auto &activity = activities_.at(label);
        lines.push_back(fit_live_line(label, duration(activity.started,
          activity.completed ? activity.ended : now), columns));
      }
      if (lines.empty())
        lines.push_back(fit_live_line(operation_, duration(started_, now), columns));
      const auto visible = std::min(lines.size(), static_cast<std::size_t>(size.ws_row));
      const auto first = lines.size() - visible;
      for (std::size_t index = first; index < lines.size(); ++index)
      {
        // Leave the last column unused: terminals differ on whether writing
        // it immediately wraps or waits for the next printable character.
        const auto &line = lines[index];
        const auto split = line.find(' ');
        if (style::color_enabled(out_) && split != std::string::npos)
          out_ << style::PROGRESS << line.substr(0, split) << style::RESET
               << line.substr(split);
        else out_ << line;
        if (index + 1 < lines.size()) out_ << '\n';
      }
      out_.flush();
#else
      (void)now;
#endif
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
        if (liveScreen_ && (screenActive_ || !order_.empty()))
        {
          if (now - started_ < milliseconds(350)) continue;
          if (screenActive_ && now - lastFrame_ < milliseconds(250)) continue;
          render_live(now);
          lastFrame_ = now;
        }
        else if (liveScreen_)
        {
          // Generic waits may follow instructions already printed on the
          // main screen, such as a browser authorization URL and code. Keep
          // those instructions visible while reporting measured elapsed time.
          if (now - started_ < milliseconds(350)) continue;
          if (!genericAnnounced_)
          {
            style::message(out_, style::MessageKind::progress, operation_ + "...");
            genericAnnounced_ = true;
            lastHeartbeat_ = now;
          }
          else if (now - lastHeartbeat_ >= seconds(10))
          {
            style::message(out_, style::MessageKind::progress,
              operation_ + "... " + duration(started_, now));
            lastHeartbeat_ = now;
          }
        }
        else if (now - started_ < milliseconds(350)) continue;
        else if (!order_.empty())
        {
          for (const auto &label : order_)
          {
            auto &activity = activities_.at(label);
            if (!activity.announced && now - activity.started >= milliseconds(350))
            {
              style::message(out_, style::MessageKind::progress, label + "...");
              activity.announced = true;
            }
          }
        }
        else if (!genericAnnounced_)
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
    bool liveScreen_{false};
    bool screenActive_{false};
    bool genericAnnounced_{false};
    bool stopped_{false};
    std::size_t bytes_{0};
    Clock::time_point started_{Clock::now()};
    Clock::time_point lastFrame_{};
    Clock::time_point lastHeartbeat_{};
    std::vector<std::string> history_;
    std::map<std::string, Activity> activities_;
    std::unordered_map<std::string, std::string> taskLabels_;
    std::vector<std::string> order_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::thread worker_;
  };
}

#endif
