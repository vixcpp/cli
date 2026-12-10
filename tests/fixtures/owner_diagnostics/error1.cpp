#include <vix/Print.hpp>

int main(){
    int* ptr = nullptr;
    *ptr = 10;
    vix::print("huh, ", *ptr);

    return 0;
}
