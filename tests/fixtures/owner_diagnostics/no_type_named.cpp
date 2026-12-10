#include <vector>

template <typename T>
struct ValueReader
{
  using type = typename T::value_type;
};

int main()
{
  ValueReader<int>::type value = 42;
  (void)value;
  return 0;
}
