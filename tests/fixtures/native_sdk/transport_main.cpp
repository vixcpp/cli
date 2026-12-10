#include <iostream>
int transport_value();
int main() {
  if (transport_value() != 42) return 1;
  std::cout << "TRANSPORT_OK\n";
}
