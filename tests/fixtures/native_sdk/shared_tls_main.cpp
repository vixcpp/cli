#include <iostream>

int tls_shared_value();

int main()
{
  if (tls_shared_value() != 77) return 1;
  std::cout << "TLS_SHARED_OK\n";
  return 0;
}
