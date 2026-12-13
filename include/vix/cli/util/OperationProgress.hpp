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
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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
    struct TerminalSize
    {
      std::size_t rows{24};
      std::size_t columns{80};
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
          const bool stdoutStream = &out == &std::cout;
          if (!stdoutStream && &out != &std::cerr) return false;
          const int fd = stdoutStream ? _fileno(stdout) : _fileno(stderr);
          if (_isatty(fd) == 0) return false;
          const HANDLE handle = GetStdHandle(stdoutStream ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
          DWORD mode = 0;
          return handle != INVALID_HANDLE_VALUE && GetConsoleMode(handle, &mode) != 0 &&
            (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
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
      if (wrapDisabled_)
      {
        out_ << "\033[?7h";
        wrapDisabled_ = false;
      }
      if (!enabled_) return;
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
      clear_live_locked();
      if (wrapDisabled_)
      {
        out_ << "\033[?7h";
        wrapDisabled_ = false;
      }
      for (const auto &label : order_)
      {
        const auto &activity = activities_.at(label);
        if (activity.completed)
          style::message(out_, style::MessageKind::progress,
            label + " " + duration(activity.started, activity.ended));
      }
      order_.clear();
      activities_.clear();
      taskLabels_.clear();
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

    TerminalSize terminal_size_locked() const noexcept
    {
      TerminalSize result;
      if (!interactive_) return result;
#ifdef _WIN32
      const HANDLE handle = GetStdHandle(&out_ == &std::cout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
      CONSOLE_SCREEN_BUFFER_INFO info{};
      if (handle != INVALID_HANDLE_VALUE && GetConsoleScreenBufferInfo(handle, &info) != 0)
      {
        result.rows = static_cast<std::size_t>(info.srWindow.Bottom - info.srWindow.Top + 1);
        result.columns = static_cast<std::size_t>(info.srWindow.Right - info.srWindow.Left + 1);
      }
#else
      winsize size{};
      const int fd = &out_ == &std::cout ? STDOUT_FILENO : STDERR_FILENO;
      if (::ioctl(fd, TIOCGWINSZ, &size) == 0)
      {
        if (size.ws_row) result.rows = size.ws_row;
        if (size.ws_col) result.columns = size.ws_col;
      }
#endif
      return result;
    }

    static std::string truncate_locked(std::string text, std::size_t columns)
    {
      // Keep the last cell free even on terminals that defer wrapping until
      // the next printable character. Never split a UTF-8 continuation byte.
      const std::size_t limit = columns > 1 ? columns - 1 : 1;
      if (text.size() <= limit) return text;
      if (limit <= 3) return std::string(limit, '.');
      std::size_t keep = limit - 3;
      while (keep && (static_cast<unsigned char>(text[keep]) & 0xc0) == 0x80) --keep;
      return text.substr(0, keep) + "...";
    }

    void clear_live_locked()
    {
      if (interactive_ && renderedRows_)
      {
        // A height reduction can scroll the top of the old live region away.
        // Only rows still visible on the resized screen may be addressed.
        const auto rows = std::min(renderedRows_, terminal_size_locked().rows);
        for (std::size_t row = 0; row < rows; ++row)
        {
          out_ << "\r\033[2K";
          if (row + 1 < rows) out_ << "\033[1A";
        }
        out_ << std::flush;
        renderedRows_ = 0;
      }
    }

    void render_live_locked(Clock::time_point now)
    {
      clear_live_locked();
      const auto size = terminal_size_locked();
      const std::size_t capacity = std::min<std::size_t>(8, size.rows > 2 ? size.rows - 2 : 1);
      std::vector<std::string> lines;
      if (order_.empty())
      {
        lines.push_back(operation_ + "... " + duration(started_, now));
        genericAnnounced_ = true;
      }
      else
      {
        const auto first = order_.size() > capacity ?
          order_.size() - capacity + (capacity > 1 ? 1 : 0) : 0;
        if (first && capacity > 1)
          lines.push_back("... " + std::to_string(first) + " earlier activities");
        for (std::size_t index = first; index < order_.size(); ++index)
        {
          const auto &label = order_[index];
          const auto &activity = activities_.at(label);
          lines.push_back(label + " " + duration(activity.started,
            activity.completed ? activity.ended : now));
        }
      }
      // Keep wrap disabled for the entire live region. Some emulators reflow
      // existing main-screen rows when the window changes size if wrap mode
      // is enabled at resize time, even when those rows did not wrap before.
      // finish() restores the mode before any final history or program output.
      wrapDisabled_ = true;
      out_ << "\033[?7l";
      for (std::size_t index = 0; index < lines.size(); ++index)
      {
        if (index) out_ << '\n';
        const auto line = truncate_locked(lines[index], size.columns);
        const auto split = line.find(' ');
        if (style::color_enabled(out_) && !line.starts_with("...") && split != std::string::npos)
          out_ << style::PROGRESS << line.substr(0, split) << style::RESET << line.substr(split);
        else out_ << line;
      }
      out_ << std::flush;
      renderedRows_ = lines.size();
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
        if (interactive_)
        {
          if (now - lastDisplay_ < milliseconds(250)) continue;
          render_live_locked(now);
          lastDisplay_ = now;
        }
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
    bool wrapDisabled_{false};
    std::size_t renderedRows_{0};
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
