#ifndef VIX_CLI_PRIVATE_CHILD_SETUP_HPP
#define VIX_CLI_PRIVATE_CHILD_SETUP_HPP
#ifndef _WIN32
#include <cerrno>
#include <cstddef>
#include <fcntl.h>
#include <unistd.h>

namespace vix::commands::RunCommand::detail
{
  // Private, fixed-size pre-exec evidence transport. The child only writes
  // POD bytes and exits; semantic construction belongs to the parent.
  enum class SetupStage : int { gate, stdout_redirect, stderr_redirect, directory, environment, execute };
  struct SetupFailure { SetupStage stage{}; int error{}; };
  class ChildSetupPipe
  {
    int read_{-1};
    int write_{-1};
  public:
    ChildSetupPipe() noexcept
    {
      int fds[2];
      if (::pipe(fds) != 0) return;
      if (::fcntl(fds[0], F_SETFD, FD_CLOEXEC) < 0 ||
          ::fcntl(fds[1], F_SETFD, FD_CLOEXEC) < 0)
      { const int saved = errno; ::close(fds[0]); ::close(fds[1]); errno = saved; return; }
      read_ = fds[0]; write_ = fds[1];
    }
    ChildSetupPipe(const ChildSetupPipe &) = delete;
    ChildSetupPipe &operator=(const ChildSetupPipe &) = delete;
    ~ChildSetupPipe() { if (read_ >= 0) ::close(read_); if (write_ >= 0) ::close(write_); }
    bool valid() const noexcept { return read_ >= 0; }
    void child() noexcept { ::close(read_); read_ = -1; }
    void parent() noexcept { ::close(write_); write_ = -1; }
    [[noreturn]] void fail(SetupStage stage, int error) noexcept
    {
      const SetupFailure failure{stage, error};
      const char *data = reinterpret_cast<const char *>(&failure);
      std::size_t left = sizeof(failure);
      while (left)
      {
        const ssize_t n = ::write(write_, data, left);
        if (n > 0) { data += n; left -= static_cast<std::size_t>(n); }
        else if (n < 0 && errno == EINTR) continue;
        else break;
      }
      ::_exit(127);
    }
    // Called after releasing any start gate. Successful exec closes the writer.
    // -1 is transport failure, 0 successful EOF, 1 a complete setup report.
    int receive(SetupFailure &failure) noexcept
    {
      char *data = reinterpret_cast<char *>(&failure);
      std::size_t received = 0;
      while (received < sizeof(failure))
      {
        const ssize_t n = ::read(read_, data + received, sizeof(failure) - received);
        if (n > 0) received += static_cast<std::size_t>(n);
        else if (n < 0 && errno == EINTR) continue;
        else if (n == 0 && received == 0) return 0;
        else return -1;
      }
      return 1;
    }
  };
}
#endif
#endif
