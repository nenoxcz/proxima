#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char** argv) {
    printf("Hello from a Windows exe! argc=%d argv0=%s\n", argc, argv[0]);
    char* p = malloc(100); strcpy(p, "heap ok"); puts(p); free(p);
    return 7;
}
