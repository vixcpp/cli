#include <vix/concurrency/ExecutionResource.hpp>
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
int main() {
  auto execution = vix::concurrency::ExecutionResource::create({2, 0});
  if (!execution) return 1;
  std::atomic<int> started{0};
  auto work = [&]() {
    started.fetch_add(1);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (started.load() < 2 && std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    return started.load();
  };
  auto first = execution.value().submit(work);
  auto second = execution.value().submit(work);
  if (!first || !second) return 2;
  auto a = first.value().take_completion();
  auto b = second.value().take_completion();
  if (!a || !b || a.value().take() != 2 || b.value().take() != 2) return 3;
  std::cout << "CONCURRENCY_OK\n";
}
