// std::thread, mutex, condition_variable, call_once, thread-safe statics, thread_local destructors, async/future.
#include <atomic>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

static std::atomic<int> g_destroyed{0};
struct Tl {
  int v = 7;
  ~Tl() { g_destroyed++; }
};
static thread_local Tl t_obj;

static int once_calls;
static std::once_flag once;
static int init_calls;
static int get_static() {
  static int v = (init_calls++, 42); // thread-safe local static
  return v;
}

int main() {
  // mutex + threads
  std::mutex m;
  long sum = 0;
  std::vector<std::thread> ts;
  for (int i = 0; i < 4; i++)
    ts.emplace_back([&, i] {
      for (int k = 0; k < 1000; k++) {
        std::lock_guard<std::mutex> g(m);
        sum += i + 1;
      }
      std::call_once(once, [] { once_calls++; });
      if (get_static() != 42 || t_obj.v != 7) sum = -1000000;
    });
  for (auto &t : ts) t.join();
  if (sum != 1000L * (1 + 2 + 3 + 4)) return 1;
  if (once_calls != 1 || init_calls != 1) return 2;
  if (g_destroyed != 4) return 3; // each worker's thread_local was destroyed at thread exit

  // condition variable handshake
  std::mutex cm;
  std::condition_variable cv;
  bool ready = false;
  int got = 0;
  std::thread waiter([&] {
    std::unique_lock<std::mutex> l(cm);
    cv.wait(l, [&] { return ready; });
    got = 99;
  });
  { std::lock_guard<std::mutex> l(cm); ready = true; }
  cv.notify_one();
  waiter.join();
  if (got != 99) return 4;

  // async / future / promise
  auto f = std::async(std::launch::async, [] { return 6 * 7; });
  if (f.get() != 42) return 5;
  std::promise<int> p;
  std::thread([&] { p.set_value(5); }).detach();
  if (p.get_future().get() != 5) return 6;
  return 0;
}
