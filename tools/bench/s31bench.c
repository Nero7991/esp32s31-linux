#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>

static uint64_t now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000000000ull+t.tv_nsec;}
#define RUN(name,n,body) do{uint64_t t0=now();body;uint64_t t1=now();printf("%-26s %8u ops %7u us  %6u ns/op\n",name,(unsigned)(n),(unsigned)((t1-t0)/1000),(unsigned)((t1-t0)/(n)));fflush(stdout);}while(0)
static volatile uint32_t sink;
__attribute__((noinline)) static uint32_t spin(uint32_t n){ __asm__ volatile("1: addi %0,%0,-1\n bnez %0,1b":"+r"(n)); return n;}
__attribute__((noinline)) static uint32_t rd32(const volatile uint8_t *p,uint32_t len,uint32_t reps){uint32_t s=0;for(uint32_t r=0;r<reps;r++)for(uint32_t i=0;i+4<=len;i+=4)s+=*(const volatile uint32_t*)(p+i);return s;}
__attribute__((noinline)) static void wr32(volatile uint8_t *p,uint32_t len,uint32_t reps){for(uint32_t r=0;r<reps;r++)for(uint32_t i=0;i+4<=len;i+=4)*(volatile uint32_t*)(p+i)=i;}
__attribute__((noinline)) static uint32_t fn(uint32_t x){return x*2654435761u+1;}
int main(int argc,char**argv){
  static uint8_t small[16384+8] __attribute__((aligned(64)));
  uint32_t big_sz=4u<<20; uint8_t*big=malloc(big_sz); memset(big,1,big_sz);
  RUN("spin (2 insn)",20000000u,sink=spin(20000000u));
  RUN("aligned load L1",4000000u,sink=rd32(small,16000,1000));
  RUN("misaligned load L1",40000u,sink=rd32(small+1,16000,10));
  RUN("aligned store L1",4000000u,wr32(small,16000,1000));
  RUN("misaligned store L1",40000u,wr32(small+1,16000,10));
  RUN("seq read 4MB (word)",1048576u,sink=rd32(big,big_sz,1));
  RUN("seq read 4MB again",1048576u,sink=rd32(big,big_sz,1));
  {uint32_t x=12345,s=0;RUN("random read 4MB",200000u,for(uint32_t i=0;i<200000u;i++){x=x*1664525u+1013904223u;s+=big[(x>>8)%big_sz];}sink=s);}
  {uint32_t x=12345,s=0;RUN("random read 64KB",200000u,for(uint32_t i=0;i<200000u;i++){x=x*1664525u+1013904223u;s+=big[(x>>8)%65536];}sink=s);}
  {uint32_t x=12345,s=0;RUN("page-stride read (4K)",200000u,for(uint32_t i=0;i<200000u;i++){s+=big[(i*4096u)%big_sz];}sink=s);}
  {uint32_t s=1;RUN("call noinline fn",2000000u,for(uint32_t i=0;i<2000000u;i++)s=fn(s);sink=s);}
  {volatile uint64_t a=0x123456789abcull;volatile uint32_t b=977;uint64_t s=0;RUN("u64 / u32",200000u,for(uint32_t i=0;i<200000u;i++)s+=a/(b+i);sink=(uint32_t)s);}
  {volatile uint32_t a=0x12345678;volatile uint32_t b=977;uint32_t s=0;RUN("u32 / u32",2000000u,for(uint32_t i=0;i<2000000u;i++)s+=a/(b+i);sink=s);}
  {static uint32_t at;RUN("atomic add (lr/sc|amo)",1000000u,for(uint32_t i=0;i<1000000u;i++)__atomic_fetch_add(&at,1,__ATOMIC_SEQ_CST));}
  {static uint32_t at;uint32_t e;RUN("atomic cas",1000000u,for(uint32_t i=0;i<1000000u;i++){e=at;__atomic_compare_exchange_n(&at,&e,e+1,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);});}
  RUN("syscall getppid",100000u,for(uint32_t i=0;i<100000u;i++)syscall(SYS_getppid));
  RUN("malloc/free 64B",200000u,for(uint32_t i=0;i<200000u;i++){void*p=malloc(64);sink=(uintptr_t)p;free(p);});
  {char buf[64];RUN("snprintf %d",100000u,for(uint32_t i=0;i<100000u;i++){snprintf(buf,sizeof buf,"%d",i);sink=buf[0];});}
  {volatile double d=1.0001;double s=0;RUN("double mul+add (softfp)",200000u,for(uint32_t i=0;i<200000u;i++)s=s*d+1.0;sink=(uint32_t)s);}
  RUN("memcpy 4K L1",100000u,for(uint32_t i=0;i<100000u;i++){memcpy(small,small+8192,4096);});
  RUN("memcpy 1MB",4u,for(uint32_t i=0;i<4u;i++){memcpy(big,big+(2u<<20),1u<<20);});
  return 0;}
