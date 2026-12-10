template <typename T>
auto use_value_type(const T &) -> typename T::value_type
{
  return {};
}

int main()
{
  auto x = use_value_type(42);
  (void)x;
  return 0;
}
