// A static data member of a class template is initialized by a ctor tied to the variable (@llvm.global_ctors entry
// with associated data); the CBC data image must not choke on that user.
#include <cstdio>
template <class T> struct Holder {
  static T instance_;
};
template <class T> T Holder<T>::instance_ = T(41) + 1;
int main() {
  if (Holder<int>::instance_ != 42) {
    std::puts("FAIL");
    return 1;
  }
  std::puts("OK");
  return 0;
}
