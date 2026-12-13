#include <vix/cli/util/OperationProgress.hpp>

#include <cassert>
#include <chrono>
#include <sstream>
#include <thread>

int main()
{
  using vix::cli::util::OperationProgress;
  using vix::engine::Event;
  using vix::engine::EventKind;
  using namespace std::chrono_literals;
  std::ostringstream output;
  {
    OperationProgress progress{"Building", output};
    progress.set_total(4);
    progress.observe(Event{EventKind::TaskStarted, {}, "compile:first"});
    progress.observe(Event{EventKind::TaskStarted, {}, "compile:second"});
    progress.observe(Event{EventKind::TaskFinished, {}, "compile:first"});
    std::this_thread::sleep_for(600ms);
    progress.finish();
  }
  const auto rendered = output.str();
  assert(rendered.find("Compiling first") != std::string::npos);
  assert(rendered.find("Compiling second") != std::string::npos);
  assert(rendered.find("Compiling first 0.") != std::string::npos);
  assert(rendered.find("Compiling second 0.") != std::string::npos);
  assert(rendered.find("Compiling first 0.") < rendered.find("Compiling second 0."));
  assert(rendered.find("(incomplete)") != std::string::npos);
  assert(rendered.find('%') == std::string::npos);
  assert(rendered.find('\033') == std::string::npos);
  assert(rendered.find('\r') == std::string::npos);

  std::ostringstream unknown;
  {
    OperationProgress progress{"Resolving packages", unknown};
    std::this_thread::sleep_for(600ms);
  }
  assert(unknown.str().find("Resolving packages...") != std::string::npos);
  assert(unknown.str().find('%') == std::string::npos);

  std::ostringstream quietWarmRun;
  {
    OperationProgress progress{"Building", quietWarmRun, false, false, false, false};
    std::this_thread::sleep_for(600ms);
  }
  assert(quietWarmRun.str().empty());

  std::ostringstream verboseWaiting;
  {
    vix::cli::util::ProgressScope scope{false, true};
    OperationProgress waiting{"Waiting for authorization", verboseWaiting,
      false, false, true};
    std::this_thread::sleep_for(600ms);
    waiting.finish();
  }
  assert(verboseWaiting.str().find("Waiting for authorization...") != std::string::npos);
  assert(verboseWaiting.str().find("Waiting for authorization 0.") != std::string::npos);

  std::ostringstream tests;
  {
    OperationProgress progress{"Building tests", tests};
    progress.set_phase("Testing", 2, "tests");
    progress.observe(Event{EventKind::TaskStarted, {}, "test:one"});
    progress.observe(Event{EventKind::TaskFinished, {}, "test:one"});
    std::this_thread::sleep_for(600ms);
  }
  assert(tests.str().find("Testing one 0.") != std::string::npos);
  assert(tests.str().find('%') == std::string::npos);

  std::ostringstream transfer;
  {
    OperationProgress progress{"Downloading package", transfer};
    std::this_thread::sleep_for(1200ms);
    progress.transferred(2 * 1024 * 1024);
  }
  assert(transfer.str().find("2097152 bytes") != std::string::npos);
  assert(transfer.str().find("B/s") != std::string::npos);

  std::ostringstream quiet;
  {
    OperationProgress progress{"Building", quiet, true};
    progress.set_total(1);
    progress.observe(Event{EventKind::TaskStarted, {}, "compile:quiet"});
    std::this_thread::sleep_for(400ms);
  }
  assert(quiet.str().empty());
}
