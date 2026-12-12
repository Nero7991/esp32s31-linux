#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
static uint64_t now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000000000ull+t.tv_nsec;}
static long flt(void){struct rusage r;getrusage(RUSAGE_SELF,&r);return r.ru_minflt;}
static volatile uintptr_t sink;
#define RUN(name,n,body) do{long f0=flt();uint64_t t0=now();body;uint64_t t1=now();long f1=flt();printf("%-30s %7u ops %8u us %7u ns/op  faults %ld\n",name,(unsigned)(n),(unsigned)((t1-t0)/1000),(unsigned)((t1-t0)/(n)),f1-f0);fflush(stdout);}while(0)
int main(void){
  static const int sizes[]={16,64,256,1024,4096,16384};
  char nm[64];
  for(unsigned k=0;k<6;k++){int sz=sizes[k];
    snprintf(nm,sizeof nm,"malloc/free %d (fresh)",sz);
    RUN(nm,20000u,for(uint32_t i=0;i<20000u;i++){void*p=malloc(sz);sink=(uintptr_t)p;free(p);});
    void*pin=malloc(sz);
    snprintf(nm,sizeof nm,"malloc/free %d (1 pinned)",sz);
    RUN(nm,20000u,for(uint32_t i=0;i<20000u;i++){void*p=malloc(sz);sink=(uintptr_t)p;free(p);});
    sink=(uintptr_t)pin;}
  RUN("mmap+munmap 4K (untouched)",20000u,for(uint32_t i=0;i<20000u;i++){void*p=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);sink=(uintptr_t)p;munmap(p,4096);});
  RUN("mmap+touch+munmap 4K",20000u,for(uint32_t i=0;i<20000u;i++){char*p=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);p[0]=1;munmap(p,4096);});
  {char*p=mmap(0,2u<<20,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);RUN("first-touch page fault",512u,for(uint32_t i=0;i<512u;i++)p[i*4096]=1);RUN("re-touch same pages",512u,for(uint32_t i=0;i<512u;i++)p[i*4096]=2);munmap(p,2u<<20);}
  RUN("brk grow+shrink 4K",20000u,for(uint32_t i=0;i<20000u;i++){sbrk(4096);sbrk(-4096);});
  RUN("fork+exit+wait",200u,for(uint32_t i=0;i<200u;i++){pid_t c=fork();if(!c)_exit(0);waitpid(c,0,0);});
  RUN("vfork+exec /bin/true+wait",100u,for(uint32_t i=0;i<100u;i++){pid_t c=vfork();if(!c){execl("/bin/true","true",(char*)0);_exit(1);}waitpid(c,0,0);});
  {int fd[2];pipe(fd);char b[64];RUN("pipe write+read 64B",50000u,for(uint32_t i=0;i<50000u;i++){write(fd[1],b,64);read(fd[0],b,64);});}
  return 0;}
