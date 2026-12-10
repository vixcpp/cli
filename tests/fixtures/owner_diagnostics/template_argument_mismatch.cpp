template <typename T, int N>
struct Buffer
{
  T data[N];
};

int main()
{
  Buffer<int, double> buffer{};
  (void)buffer;
  return 0;
}
