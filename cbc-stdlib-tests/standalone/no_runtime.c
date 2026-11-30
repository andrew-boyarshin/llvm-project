#include <stdio.h>
#include <string.h>
int main(){FILE*f=fopen("/proc/self/maps","r");char l[512];int rt=0,hp=0;while(fgets(l,512,f)){if(strstr(l,"cangjie-runtime"))rt=1;if(strstr(l,"cbcengine-helper"))hp=1;}return rt || hp;}
