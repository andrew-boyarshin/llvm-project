// --gc-sections and constructors tied to template static members (agents/36 D3): the result must be the one of a
// native --gc-sections link. Explicit instantiations are in llvm.used and constructors of comdat variables are roots, so
// every constructor runs: unused=1 used=1 both=1.
#include <stdio.h>
#include "gc_cnt.h"
int counter_unused, counter_used, counter_both;
template struct Cnt<1>;   // defined, referenced by nobody
template struct Cnt<2>;   // defined, referenced from b.cpp only
template struct Cnt<3>;   // defined here and in b.cpp, referenced from both
void touch2(); void touch3();
void touch3a() { (void)&Cnt<3>::inst; }
int main() { touch2(); touch3a(); touch3(); printf("unused=%d used=%d both=%d\n", counter_unused, counter_used, counter_both); return 0; }
