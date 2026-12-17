// Upper bound for what a machine outliner could save in CBC code (agents/39-cjmp-engine-size.md, section 13.3).
//
//   insts_review.py outline insts.tsv out        # writes out.tok and out.nocall.tok
//   c++ -O2 -o outline_estimate outline_estimate.cpp
//   ./outline_estimate out.tok 5 2               # a call of 5 bytes, a ret of 2 bytes at the end of the outlined function
//   ./outline_estimate out.nocall.tok 4 1        # a fragment call of 4 bytes, an end marker of 1, no calls inside fragments
//
// Input lines: "segment size token". A segment is a straight run of instructions without branches; a token is the text
// of the instruction with its operands. For each length from 32 down to 2 it takes the sequences that occur at least twice
// and gains (c-1)*B - callCost*c - endCost - overhead bytes, greedily by gain, without overlaps. The overhead is what one more
// method costs: 40 bytes today (definition, name lookup, name, header), about 8 with the image format of agents/41.
// It ignores which registers are live around the call, which is why it is an upper bound.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>
typedef unsigned long long u64;

int main(int argc, char **argv) {
  if (argc < 4) {
    fprintf(stderr, "usage: %s tokens callCost endCost\n", argv[0]);
    return 1;
  }
  const int CC = atoi(argv[2]), EC = atoi(argv[3]);
  std::vector<int> seg, sz, tok;
  FILE *f = fopen(argv[1], "r");
  if (!f)
    return 1;
  int a, b, c;
  while (fscanf(f, "%d %d %d", &a, &b, &c) == 3) {
    seg.push_back(a);
    sz.push_back(b);
    tok.push_back(c);
  }
  fclose(f);
  const int N = tok.size();
  std::vector<long long> cs(N + 1, 0);
  for (int i = 0; i < N; i++)
    cs[i + 1] = cs[i] + sz[i];
  for (int overhead : {40, 8}) {
    std::vector<char> used(N, 0);
    long long total = 0, nfun = 0;
    long long perLen[3] = {0, 0, 0}; // 2-4, 5-8, 9-32 instructions
    for (int k = 32; k >= 2; k--) {
      std::vector<u64> h(N - k + 1, 0);
      for (int i = 0; i + k <= N; i++) {
        u64 x = 0;
        for (int j = 0; j < k; j++)
          x = x * 1000003ULL + (u64)tok[i + j] + 1;
        h[i] = x;
      }
      std::vector<int> usedPrefix(N + 1, 0), idx;
      for (int i = 0; i < N; i++)
        usedPrefix[i + 1] = usedPrefix[i] + used[i];
      for (int i = 0; i + k <= N; i++)
        if (seg[i] == seg[i + k - 1] && usedPrefix[i + k] - usedPrefix[i] == 0)
          idx.push_back(i);
      std::sort(idx.begin(), idx.end(), [&](int x, int y) { return h[x] < h[y] || (h[x] == h[y] && x < y); });
      struct G { long long gain; size_t s, e; };
      std::vector<G> gs;
      for (size_t s = 0; s < idx.size();) {
        size_t e = s;
        while (e < idx.size() && h[idx[e]] == h[idx[s]])
          e++;
        if (e - s >= 2) {
          long long B = cs[idx[s] + k] - cs[idx[s]], n = e - s;
          long long g = (n - 1) * B - CC * n - EC - overhead;
          if (g > 0)
            gs.push_back({g, s, e});
        }
        s = e;
      }
      std::sort(gs.begin(), gs.end(), [](const G &x, const G &y) { return x.gain > y.gain; });
      for (auto &g : gs) {
        std::vector<int> sel;
        int last = -1;
        for (size_t t = g.s; t < g.e; t++) {
          int p = idx[t];
          if (p >= last) {
            bool ok = true;
            for (int j = 0; j < k; j++)
              if (used[p + j]) { ok = false; break; }
            if (ok) { sel.push_back(p); last = p + k; }
          }
        }
        long long n = sel.size();
        if (n < 2)
          continue;
        long long B = cs[sel[0] + k] - cs[sel[0]];
        long long gn = (n - 1) * B - CC * n - EC - overhead;
        if (gn <= 0)
          continue;
        for (int p : sel)
          for (int j = 0; j < k; j++)
            used[p + j] = 1;
        total += gn;
        nfun++;
        perLen[k <= 4 ? 0 : k <= 8 ? 1 : 2] += gn;
      }
    }
    printf("overhead %2d bytes per outlined method: %lld outlined methods, saves %lld bytes = %.3f MiB"
           " (sequences of 2-4 instructions %.3f, 5-8 %.3f, 9-32 %.3f)\n",
           overhead, nfun, total, total / 1048576.0, perLen[0] / 1048576.0, perLen[1] / 1048576.0, perLen[2] / 1048576.0);
  }
}
