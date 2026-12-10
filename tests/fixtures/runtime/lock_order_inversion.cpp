#include <mutex>

int main()
{
  std::mutex first;
  std::mutex second;
  { std::lock_guard<std::mutex> a(first); std::lock_guard<std::mutex> b(second); }
  { std::lock_guard<std::mutex> b(second); std::lock_guard<std::mutex> a(first); }
}
