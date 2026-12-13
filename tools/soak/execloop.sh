#!/bin/sh
# execloop.sh <seconds>: start short processes back to back (fork, exec, exit).
END=$(( $(cut -d. -f1 /proc/uptime) + $1 )); n=0
while [ "$(cut -d. -f1 /proc/uptime)" -lt "$END" ]; do
	/bin/true; /bin/true; /bin/true; /bin/true; /bin/true; /bin/true; /bin/true; /bin/true; /bin/true
	n=$((n + 10))
done
echo "execloop done, $n processes"
