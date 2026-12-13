#include <vix/cli/util/OperationProgress.hpp>

#include <chrono>
#include <iostream>
#include <string>
#include <thread>

int main(int argc, char **argv)
{
  using namespace std::chrono_literals;
  using vix::engine::Event;
  using vix::engine::EventKind;
  if (argc > 1 && std::string(argv[1]) == "waiting")
  {
    std::cout << "Visit https://registry.example/authorize\nCode: EXAMPLE\n";
    vix::cli::util::OperationProgress waiting{"Waiting for authorization", std::cout};
    std::this_thread::sleep_for(1100ms);
    waiting.finish();
    std::cout << "Authorization approved\n";
    return 0;
  }
  vix::cli::util::OperationProgress progress{"Building", std::cout};
  if (argc > 1 && std::string(argv[1]) == "resize")
  {
    for (int index = 0; index < 16; ++index)
      std::cout << "PRIOR_OUTPUT_" << index << '\n';
    progress.observe(Event{EventKind::TaskStarted, {}, "compile:first-long-target-name"});
    std::this_thread::sleep_for(500ms);
    progress.observe(Event{EventKind::TaskStarted, {}, "compile:second-long-target-name"});
    std::this_thread::sleep_for(500ms);
    progress.observe(Event{EventKind::TaskStarted, {}, "link:third-long-target-name"});
    std::this_thread::sleep_for(1250ms);
    progress.observe(Event{EventKind::TaskFinished, {}, "compile:second-long-target-name"});
    std::this_thread::sleep_for(700ms);
    progress.observe(Event{EventKind::TaskFinished, {}, "compile:first-long-target-name"});
    progress.observe(Event{EventKind::TaskFinished, {}, "link:third-long-target-name"});
    progress.finish();
    std::cout << "APPLICATION_MARKER\n";
    return 0;
  }
  progress.observe(Event{EventKind::TaskStarted, {}, "compile:first"});
  std::this_thread::sleep_for(500ms);
  progress.observe(Event{EventKind::TaskStarted, {}, "compile:second"});
  std::this_thread::sleep_for(500ms);
  if (argc > 1 && std::string(argv[1]) == "incomplete")
  {
    progress.finish();
    std::cout << "APPLICATION_MARKER\n";
    return 0;
  }
  progress.observe(Event{EventKind::TaskFinished, {}, "compile:second"});
  std::this_thread::sleep_for(350ms);
  progress.observe(Event{EventKind::TaskFinished, {}, "compile:first"});
  if (argc > 1 && std::string(argv[1]) == "many")
  {
    for (int index = 0; index < 10; ++index)
    {
      const auto id = "link:target" + std::to_string(index);
      progress.observe(Event{EventKind::TaskStarted, {}, id});
      progress.observe(Event{EventKind::TaskFinished, {}, id});
    }
    std::this_thread::sleep_for(350ms);
  }
  progress.finish();
  std::cout << "APPLICATION_MARKER\n";
}
