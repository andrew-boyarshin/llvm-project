/* __attribute__((used)) puts the variable into @llvm.used, a user that is not an instruction: the data image must not choke on it. */
#include <stdio.h>
__attribute__((used)) static int table[4] = {10, 20, 30, 40};
__attribute__((used, section("cbc_used_sec"))) int exported = 7;
int main(void) {
  volatile int i = 2;
  if (table[i] != 30 || exported != 7) {
    puts("FAIL");
    return 1;
  }
  puts("OK");
  return 0;
}
