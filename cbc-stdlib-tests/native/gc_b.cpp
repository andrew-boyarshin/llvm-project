#include "gc_cnt.h"
template struct Cnt<3>;
void touch2() { (void)&Cnt<2>::inst; }
void touch3() { (void)&Cnt<3>::inst; }
