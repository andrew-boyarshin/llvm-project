/* Data that native (assembly) code reads: native-owned. Default visibility would make the assembly's adrp/ldr
 * relocations illegal in a shared object (preemptible symbol), hidden would hide it from CBC's dlsym; protected is both. */
#define PROT __attribute__((visibility("protected")))
PROT unsigned int OPENSSL_armcap_P = 0;
PROT unsigned int OPENSSL_arm_midr = 0;
PROT unsigned int OPENSSL_armv8_rsa_neonized = 0;
