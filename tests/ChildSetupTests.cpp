#include <vix/cli/commands/run/detail/ChildSetup.hpp>
#include <sys/wait.h>
#include <stdexcept>
#include <iostream>
using namespace vix::commands::RunCommand::detail;
static void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
int main()
{
  try
  {
    for (int scenario = 0; scenario != 3; ++scenario)
    {
      ChildSetupPipe pipe;
      require(pipe.valid(), "setup pipe creation");
      const pid_t pid = ::fork();
      require(pid >= 0, "fork");
      if (pid == 0)
      {
        pipe.child();
        if (scenario == 1)
        {
          if (::chdir("/dev/null/not-a-directory") < 0) pipe.fail(SetupStage::directory, errno);
          ::_exit(5);
        }
        const char *program = scenario == 2 ? "/dev/null/not-an-executable" : "/bin/true";
        ::execl(program, program, static_cast<char *>(nullptr));
        pipe.fail(SetupStage::execute, errno);
      }
      pipe.parent();
      SetupFailure failure;
      const int received = pipe.receive(failure);
      int status = 0;
      require(::waitpid(pid, &status, 0) == pid && WIFEXITED(status), "child status ownership");
      require(WEXITSTATUS(status) == (scenario == 0 ? 0 : 127), "exact setup/exec exit");
      require(received == (scenario == 0 ? 0 : 1), "EOF or complete single POD record");
      if (scenario != 0)
      {
        require(failure.error == ENOTDIR, "original setup errno");
        require(failure.stage == (scenario == 1 ? SetupStage::directory : SetupStage::execute), "original setup stage");
        require(pipe.receive(failure) == 0, "exactly one failure record");
      }
    }
  }
  catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
