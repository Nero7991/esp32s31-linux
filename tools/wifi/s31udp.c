/*
 * s31udp: UDP flood and sink, for the raw link rate without TCP.
 *
 *   s31udp tx <addr> <port> <seconds> [size] [gap_us]   send datagrams
 *   s31udp rx <port> <seconds>                           count datagrams
 *
 * Each datagram starts with a 32-bit sequence number (network order), so the
 * receiver can tell loss from a slow sender. The peer on the host is
 * scripts/udp-peer.py. In rx mode the clock starts with the first datagram
 * and the run ends <seconds> later or after 2 s of silence.
 *
 * Build (static, for the radio image):
 *   src/out-radio/host/bin/riscv64-esp-linux-musl-gcc -O2 -static \
 *       -o s31udp tools/wifi/s31udp.c
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int do_tx(int argc, char **argv)
{
	struct sockaddr_in sa = { .sin_family = AF_INET };
	static char buf[1472];
	double secs, t0, t;
	unsigned long sent = 0, nobufs = 0, errs = 0;
	uint32_t seq = 0;
	int s, size = 1400, gap = 0;

	if (argc < 5)
		return 2;
	if (inet_pton(AF_INET, argv[2], &sa.sin_addr) != 1)
		return 2;
	sa.sin_port = htons(atoi(argv[3]));
	secs = atof(argv[4]);
	if (argc > 5)
		size = atoi(argv[5]);
	if (argc > 6)
		gap = atoi(argv[6]);
	if (size < 4 || size > (int)sizeof(buf))
		return 2;
	s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0 || connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror("socket");
		return 1;
	}
	memset(buf, 'u', sizeof(buf));
	t0 = now();
	for (;;) {
		uint32_t n = htonl(seq);

		memcpy(buf, &n, 4);
		if (send(s, buf, size, 0) == size) {
			sent++;
			seq++;
		} else if (errno == ENOBUFS || errno == EAGAIN) {
			nobufs++;
			usleep(500);
		} else {
			errs++;
			usleep(1000);
		}
		if (gap)
			usleep(gap);
		/* a clock read costs 10 us here: not for every datagram */
		if ((sent + nobufs + errs) % 16 == 0) {
			t = now();
			if (t - t0 >= secs)
				break;
		}
	}
	t = now() - t0;
	/* end marker, a few times: sequence 0xffffffff */
	memset(buf, 0xff, 4);
	for (int i = 0; i < 5; i++) {
		send(s, buf, 4, 0);
		usleep(20000);
	}
	printf("tx: %lu datagrams of %d bytes in %.2f s, %.0f kbit/s offered to the stack, ENOBUFS %lu, other errors %lu\n",
	       sent, size, t, sent * (double)size * 8 / t / 1000, nobufs, errs);
	return 0;
}

static int do_rx(int argc, char **argv)
{
	struct sockaddr_in sa = { .sin_family = AF_INET };
	static char buf[2048];
	struct pollfd pfd;
	double secs, t0 = 0, tl = 0;
	unsigned long got = 0, bytes = 0, ooo = 0;
	uint32_t maxseq = 0, first = 0;
	int s, n, big = 1 << 20;

	if (argc < 4)
		return 2;
	sa.sin_port = htons(atoi(argv[2]));
	secs = atof(argv[3]);
	s = socket(AF_INET, SOCK_DGRAM, 0);
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
	if (s < 0 || bind(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror("bind");
		return 1;
	}
	pfd.fd = s;
	pfd.events = POLLIN;
	for (;;) {
		n = poll(&pfd, 1, got ? 2000 : 30000);
		if (n <= 0)
			break;
		n = recv(s, buf, sizeof(buf), 0);
		if (n < 4)
			continue;
		{
			uint32_t seq;

			memcpy(&seq, buf, 4);
			seq = ntohl(seq);
			if (seq == 0xffffffff) {
				if (got)
					break;
				continue;
			}
			if (!got) {
				t0 = now();
				first = seq;
			} else if (seq < maxseq) {
				ooo++;
			}
			if (seq > maxseq)
				maxseq = seq;
		}
		got++;
		bytes += n;
		if (got % 16 == 0) {
			tl = now();
			if (tl - t0 >= secs)
				break;
		}
	}
	if (!got) {
		printf("rx: nothing received\n");
		return 1;
	}
	tl = now() - t0;
	printf("rx: %lu datagrams, %lu bytes in %.2f s, %.0f kbit/s, sequence span %u (lost %ld, %.1f %%), out of order %lu\n",
	       got, bytes, tl, bytes * 8.0 / tl / 1000, maxseq - first + 1,
	       (long)(maxseq - first + 1) - (long)got,
	       100.0 * ((long)(maxseq - first + 1) - (long)got) / (maxseq - first + 1), ooo);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "tx") && !do_tx(argc, argv))
		return 0;
	if (argc > 1 && !strcmp(argv[1], "rx"))
		return do_rx(argc, argv);
	fprintf(stderr, "usage: s31udp tx <addr> <port> <seconds> [size] [gap_us]\n"
			"       s31udp rx <port> <seconds>\n");
	return 2;
}
