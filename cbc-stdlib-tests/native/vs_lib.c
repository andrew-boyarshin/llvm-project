/* --version-script: only the listed definitions are exported from a CBC shared library. */
__attribute__((visibility("default"))) int vs_exported(int x) { return x + 1; }
__attribute__((visibility("default"))) int vs_hidden_by_script(int x) { return x + 2; }
