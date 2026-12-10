#include <vector>

template <typename T>
void process(const T::value_type &value)
{
  (void)value;
}

int main()
{
  process<std::vector<int>>(42);
  return 0;
}
