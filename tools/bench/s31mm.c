#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/syscall.h>
static uint64_t now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000000000ull+t.tv_nsec;}
static volatile uintptr_t sink;
int main(int c,char**v){const char*m=c>1?v[1]:"";unsigned n=c>2?atoi(v[2]):1000;uint64_t t0=now();
 if(!strcmp(m,"spin")){for(unsigned i=0;i<n;i++){volatile unsigned k=1000;while(k--);}}
 else if(!strcmp(m,"getppid")){for(unsigned i=0;i<n;i++)syscall(SYS_getppid);}
 else if(!strcmp(m,"mmap")){for(unsigned i=0;i<n;i++){void*p=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);sink=(uintptr_t)p;munmap(p,4096);}}
 else if(!strcmp(m,"fault")){char*p=mmap(0,n*4096u,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);for(unsigned i=0;i<n;i++)p[i*4096u]=1;}
 else if(!strcmp(m,"fork")){for(unsigned i=0;i<n;i++){pid_t k=fork();if(!k)_exit(0);waitpid(k,0,0);}}
 else if(!strcmp(m,"pipe")){int fd[2];char b[64];pipe(fd);for(unsigned i=0;i<n;i++){write(fd[1],b,64);read(fd[0],b,64);}}
 else {printf("modes: spin getppid mmap fault fork pipe\n");return 1;}
 uint64_t t1=now();printf("%-8s %6u ops %8u us %8u ns/op\n",m,n,(unsigned)((t1-t0)/1000),(unsigned)((t1-t0)/n));return 0;}
