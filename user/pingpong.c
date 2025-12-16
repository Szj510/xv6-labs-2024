#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{
    int p1[2], p2[2]; // p1: parent -> child, p2: child -> parent
    char buf[5];
    if (pipe(p1) < 0 || pipe(p2) < 0) {
        fprintf(2, "pipe error\n");
        exit(1);
    }
    int pid = fork();
    if (pid < 0) {
        fprintf(2, "fork error\n");
        exit(1);
    } else if (pid == 0) { // child
        close(p1[1]);
        close(p2[0]);
        int n = read(p1[0], buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            printf("%d: received %s\n", getpid(), buf);
            write(p2[1], "pong", 4);
        }
        close(p1[0]);
        close(p2[1]);
        exit(0);
    } else { // parent
        close(p1[0]);
        close(p2[1]);
        write(p1[1], "ping", 4);
        close(p1[1]);
        int n = read(p2[0], buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            printf("%d: received %s\n", getpid(), buf);
        }
        close(p2[0]);
        exit(0);
    }
}