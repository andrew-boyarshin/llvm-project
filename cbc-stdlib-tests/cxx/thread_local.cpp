// thread_local objects with destructors: per-thread instances are distinct, constructed on first use and destroyed at
// thread exit (before join returns).
#include <atomic>
#include <thread>

static std::atomic<int> g_ctor{0}, g_dtor{0};
struct Tl {
  int v;
  Tl() : v(++g_ctor) {}
  ~Tl() { g_dtor++; }
};
static thread_local Tl t_obj;
static thread_local int t_counter = 100;

int main() {
  int main_v = t_obj.v;
  if (main_v != 1) return 1;
  t_counter++;
  int worker_v = 0, worker_counter = 0;
  std::thread th([&] {
    worker_v = t_obj.v;
    worker_counter = ++t_counter;
  });
  th.join();
  if (worker_v != 2 || worker_counter != 101) return 2; // not shared with the main thread
  if (g_dtor != 1) return 3;                             // the worker's object is gone, the main one is alive
  if (t_counter != 101 || t_obj.v != 1) return 4;
  return 0;
}
