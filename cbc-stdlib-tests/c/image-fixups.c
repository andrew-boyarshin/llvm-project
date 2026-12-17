#include <stdlib.h>
#include <string.h>

/* The data image holds pointers that are only known at load time (agents/44). Each kind has a check with its own
 * exit code: function pointers (the stubs of the functions), pointers to other data of the image, with and without an
 * offset, pointers in packed (unaligned) slots, a pointer to a native function, and the addresses called from native
 * code. */

typedef int (*op_t)(int, int);

/* Only the table below names these: no call in the code does. */
static int add(int a, int b) { return a + b; }
static int sub(int a, int b) { return a - b; }
static int mul(int a, int b) { return a * b; }
__attribute__((noinline)) static int cmp_int(const void *a, const void *b) {
  int x = *(const int *)a, y = *(const int *)b;
  return (x > y) - (x < y);
}

static const op_t ops[] = {add, sub, mul, add, mul};

/* Pointers to data, to the middle of data and from data to data. */
static int numbers[8] = {10, 20, 30, 40, 50, 60, 70, 80};
static int *const numbers_ptr = numbers;
static int *const numbers_mid = &numbers[3];
static int *const ptr_table[] = {&numbers[0], &numbers[7], numbers_ptr ? &numbers[2] : 0};
struct node {
  int value;
  struct node *next;
  op_t fn;
};
static struct node n3 = {3, 0, mul};
static struct node n2 = {2, &n3, sub};
static struct node n1 = {1, &n2, add};

/* The same, in slots that are not 8-byte aligned: they stay on the older paths. */
#pragma pack(push, 1)
struct packed {
  char tag;
  op_t fn;
  int *data;
  char tail;
};
#pragma pack(pop)
static struct packed pk = {'p', add, &numbers[1], 'q'};

/* A function that is not CBC code: the pointer is the native address. */
static size_t (*const native_fn)(const char *) = strlen;
static const char *const words[] = {"one", "three", "fifteen"};

/* Called by native code (qsort) through a pointer from the image. */
static int (*const comparator)(const void *, const void *) = cmp_int;

int main(void) {
  /* function pointers */
  if (ops[0](6, 3) != 9)
    return 10;
  if (ops[1](6, 3) != 3)
    return 11;
  if (ops[2](6, 3) != 18)
    return 12;
  if (ops[3] != ops[0] || ops[4] != ops[2] || ops[0] == ops[1])
    return 13;
  /* data pointers */
  if (numbers_ptr != numbers || *numbers_ptr != 10)
    return 20;
  if (numbers_mid != &numbers[3] || *numbers_mid != 40)
    return 21;
  if (*ptr_table[0] != 10 || *ptr_table[1] != 80 || *ptr_table[2] != 30)
    return 22;
  /* a list through data and function pointers */
  int sum = 0, calls = 0;
  for (struct node *n = &n1; n; n = n->next) {
    sum += n->fn(n->value + 4, n->value);
    ++calls;
  }
  if (calls != 3 || sum != 6 + 4 + 21)
    return 30;
  /* packed slots */
  if (pk.tag != 'p' || pk.tail != 'q' || pk.data != &numbers[1] || *pk.data != 20)
    return 40;
  op_t f;
  memcpy(&f, (char *)&pk + 1, sizeof f);
  if (f(2, 5) != 7)
    return 41;
  /* a native function */
  if (native_fn(words[2]) != 7)
    return 50;
  /* native code calls the comparator */
  int v[6] = {5, 3, 9, 1, 7, 2};
  qsort(v, 6, sizeof v[0], comparator);
  for (int i = 1; i < 6; ++i)
    if (v[i - 1] > v[i])
      return 60;
  return 0;
}
