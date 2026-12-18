// A native constructor/destructor is emitted once and aliased (C1 -> C2, D1 -> D2). The partitioner used to
// delete the body of the aliasee and leave the alias behind: invalid IR, and an assertion in the inliner pipeline
// of ld.lld (agents/31 §5.7). Native and bytecode callers of native and bytecode constructors/destructors.
#include <stdio.h>

static int dead = 0;

struct S {
  [[clang::cbc(native)]] S(int x);
  [[clang::cbc(native)]] ~S();
  int v;
};
S::S(int x) : v(x) {}
S::~S() { dead += 1; }

struct Base {
  [[clang::cbc(native)]] Base() : id(1) {}
  [[clang::cbc(native)]] virtual ~Base();
  virtual int who() const { return id; }
  int id;
};
Base::~Base() { dead += 10; }

struct Derived : Base {
  Derived() { id = 2; }          // bytecode constructor calling a native base constructor
  ~Derived() override { dead += 100; }
  int who() const override { return id * 10; }
};

[[clang::cbc(native)]] static int fromNative() {
  S s(5);                        // native caller, native ctor/dtor
  Derived d;                     // native caller, bytecode ctor/dtor
  return s.v + d.who();
}

int main() {
  int bad = 0;
  if (fromNative() != 25 || dead != 111) { printf("FAIL native caller %d\n", dead); bad = 1; }
  dead = 0;
  {
    S s(7);                      // bytecode caller, native ctor/dtor
    if (s.v != 7) { puts("FAIL ctor"); bad = 1; }
  }
  if (dead != 1) { puts("FAIL dtor"); bad = 1; }
  dead = 0;
  Base *b = new Derived;         // delete through the base: virtual deleting destructor
  if (b->who() != 20) { puts("FAIL virtual call"); bad = 1; }
  delete b;
  if (dead != 110) { printf("FAIL virtual dtor %d\n", dead); bad = 1; }
  puts(bad ? "FAILED" : "OK");
  return bad;
}
