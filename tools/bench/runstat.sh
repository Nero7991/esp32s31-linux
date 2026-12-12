#!/bin/sh
# Per workload: clear the cache counters, run, print counters.
for t in "spin 20000" "getppid 100000" "pipe 20000" "mmap 5000" "fault 1024" "fork 100"; do
  echo 1 > /proc/s31cachestat; s31mm $t; cat /proc/s31cachestat
done
echo STAT-END
