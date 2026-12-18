/* Test-only binfmt interpreter, registered only inside the isolated UML guest. */
#include <unistd.h>
#include <stdlib.h>
int main(int argc, char **argv)
{
    char **args = calloc(argc + 6, sizeof(*args));
    if (!args) return 1;
    args[0] = "/qemu-arm";
    args[1] = "-B"; args[2] = "0x100000000";
    args[3] = "-cpu"; args[4] = "arm1176";
    for (int i = 1; i < argc; i++) args[i+4] = argv[i];
    execv(args[0], args);
    return 1;
}
