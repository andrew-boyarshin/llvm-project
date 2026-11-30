/* Host-triple main for CBC PIE executables (linked as libcbc-main.a).
 *
 * The executable carries its CBC and its trampoline table (lld/CBC/CBCWrap.cpp). Nothing here needs the Cangjie
 * runtime: __cbc_embed_load registers the CBC with the engine, binds it to the trampolines of this executable and
 * runs the image's static initialisation (__cbc_lib_start); then the CBC `main` is entered through its trampoline
 * like any other native -> CBC call. Compiled without -fcbc. */

/* Defined by the wrap of this executable: the trampoline of the CBC entry (`main` of the program). */
extern long __cbc_entry(void);
extern void __cbc_embed_load(void);

int main(int argc, char **argv) {
  (void)argc;
  (void)argv; /* the CBC reads its arguments from /proc/self/cmdline (crt __cbc_args) */
  __cbc_embed_load();
  return (int)__cbc_entry();
}
