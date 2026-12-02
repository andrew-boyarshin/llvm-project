extern int counter_unused, counter_used, counter_both;
template <int N> struct Cnt {
  Cnt() { if (N == 1) ++counter_unused; else if (N == 2) ++counter_used; else ++counter_both; }
  static Cnt inst;
};
template <int N> Cnt<N> Cnt<N>::inst;
