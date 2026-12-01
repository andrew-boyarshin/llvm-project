[[clang::cbc(native)]] int thrower(int x) {
  try { if (x) throw x; } catch (int v) { return v; }
  return 0;
}
int main() { return thrower(0); }
