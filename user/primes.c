#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "user/user.h"

int 
main(int argc, char *argv[])
{
    int p[2];
    if (pipe(p) < 0) {
        fprintf(2, "pipe error\n");
        exit(1);
    }
    int pid = fork();
    if (pid < 0) {
        fprintf(2, "fork error\n");
        exit(1);
    } else if (pid == 0) { // child (B)
        close(p[1]);
        int x;
        while (read(p[0], &x, sizeof(x)) == sizeof(x)) {
            printf("prime %d\n", x);
            int p2[2];
            if (pipe(p2) < 0) {
                fprintf(2, "pipe error\n");
                exit(1);
            } 
            int pid2 = fork();
            if (pid2 < 0) {
                fprintf(2, "fork error\n");
                exit(1);
            } else if (pid2 == 0) { // process C
                close(p2[1]);
                close(p[0]);
                p[0] = p2[0];
                continue;
            } else {
                close(p2[0]);
                int y;
                while (read(p[0], &y, sizeof(y)) == sizeof(y)) {
                    if (y % x != 0) {
                        write(p2[1], &y, sizeof(y));
                    }
                }
                close(p[0]);
                close(p2[1]);
                wait((int*)0);
                exit(0);
            }
        }
        close(p[0]);
        exit(0);
    } else { // parent
        close(p[0]);
        for (int i = 2; i <= 280; i++) {
            write(p[1], &i, sizeof(i));
        }
        close(p[1]);
        wait((int*)0);
        exit(0);
    }
}