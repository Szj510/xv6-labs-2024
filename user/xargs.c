#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "kernel/param.h"
#include "kernel/fcntl.h"

#define LINE_MAX 512

int
main(int argc, char *argv[])
{
  if(argc < 2){
    fprintf(2, "usage: xargs command [args...]\n");
    exit(1);
  }

  char line[LINE_MAX];
  int li = 0;
  char c;
  int rn;

  // read stdin one char at a time, process each newline-terminated line
  while((rn = read(0, &c, 1)) > 0){
    if(c == '\n'){
      line[li] = '\0';

      // build argv for exec: start with command given to xargs
      char *pargv[MAXARG];
      int parc = 0;
      for(int i = 1; i < argc && parc < MAXARG-1; i++){
        pargv[parc++] = argv[i];
      }

      // tokenize the line by spaces and tabs, append tokens
      char *p = line;
      while(*p && parc < MAXARG-1){
        // skip spaces and tabs
        while(*p == ' ' || *p == '\t') p++;
        if(*p == '\0') break;
        pargv[parc++] = p;
        // advance to next whitespace or end, replace with '\0'
        while(*p && *p != ' ' && *p != '\t') p++;
        if(*p){
          *p = '\0';
          p++;
        }
      }
      pargv[parc] = 0;

      // if no extra args on the line and parc==initial command args,
      // still run the command (consistent with simple xargs behavior)
      int pid = fork();
      if(pid < 0){
        fprintf(2, "xargs: fork failed\n");
        // continue to next line
      } else if(pid == 0){
        // child: exec the command
        exec(pargv[0], pargv);
        // exec failed
        fprintf(2, "xargs: exec %s failed\n", pargv[0]);
        exit(1);
      } else {
        // parent: wait for child
        wait((int*)0);
      }

      // reset line buffer
      li = 0;
    } else {
      if(li < LINE_MAX-1){
        line[li++] = c;
      }
      // else: discard extra chars in line
    }
  }

  // handle last line if not newline-terminated (EOF after data)
  if(li > 0){
    line[li] = '\0';
    char *pargv[MAXARG];
    int parc = 0;
    for(int i = 1; i < argc && parc < MAXARG-1; i++){
      pargv[parc++] = argv[i];
    }
    char *p = line;
    while(*p && parc < MAXARG-1){
      while(*p == ' ' || *p == '\t') p++;
      if(*p == '\0') break;
      pargv[parc++] = p;
      while(*p && *p != ' ' && *p != '\t') p++;
      if(*p){
        *p = '\0';
        p++;
      }
    }
    pargv[parc] = 0;

    int pid = fork();
    if(pid < 0){
      fprintf(2, "xargs: fork failed\n");
    } else if(pid == 0){
      exec(pargv[0], pargv);
      fprintf(2, "xargs: exec %s failed\n", pargv[0]);
      exit(1);
    } else {
      wait((int*)0);
    }
  }

  exit(0);
}