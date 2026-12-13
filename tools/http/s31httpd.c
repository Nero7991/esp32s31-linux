// SPDX-License-Identifier: MIT
/*
 * s31httpd: a small static HTTP server for the board.
 *
 * Usage: s31httpd [port [directory]]      (default 8080, /tmp/www)
 *
 * GET and HEAD only. Serves files below the directory, "index.html" for a
 * directory, and a built-in page at /status with uptime, memory and the chip
 * temperature. One connection at a time (fork costs about 12 ms here and the
 * link carries about 2 Mbit/s, so there is nothing to gain from more).
 *
 * Build (static, from the radio image's toolchain):
 *   src/out-radio/host/bin/riscv64-esp-linux-musl-gcc -Os -Wall -Werror \
 *       -static -s -o s31httpd tools/http/s31httpd.c
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

static const char *root = "/tmp/www";

static int send_all(int fd, const char *p, size_t n)
{
	while (n) {
		ssize_t w = write(fd, p, n);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		p += w;
		n -= w;
	}
	return 0;
}

static void reply(int fd, int code, const char *text, const char *type,
		  const char *body, size_t len, int head)
{
	char h[256];
	int n = snprintf(h, sizeof(h),
			 "HTTP/1.0 %d %s\r\nContent-Type: %s\r\n"
			 "Content-Length: %zu\r\nConnection: close\r\n\r\n",
			 code, text, type, len);

	if (send_all(fd, h, n) == 0 && !head && len)
		send_all(fd, body, len);
}

static void fail(int fd, int code, const char *text, int head)
{
	reply(fd, code, text, "text/plain", text, strlen(text), head);
}

static size_t slurp(const char *path, char *buf, size_t size)
{
	int f = open(path, O_RDONLY);
	ssize_t n;

	if (f < 0)
		return 0;
	n = read(f, buf, size - 1);
	close(f);
	if (n < 0)
		n = 0;
	buf[n] = 0;
	return n;
}

static long meminfo(const char *all, const char *key)
{
	const char *p = strstr(all, key);

	return p ? strtol(p + strlen(key), NULL, 10) : -1;
}

static void status(int fd, int head)
{
	char mem[2048], up[64], temp[32], ver[256], body[1024];
	long mdeg;
	int n;

	slurp("/proc/meminfo", mem, sizeof(mem));
	slurp("/proc/uptime", up, sizeof(up));
	slurp("/proc/version", ver, sizeof(ver));
	mdeg = slurp("/sys/class/hwmon/hwmon0/temp1_input", temp, sizeof(temp)) ?
		strtol(temp, NULL, 10) : -1;
	ver[strcspn(ver, "\n")] = 0;
	n = snprintf(body, sizeof(body),
		     "<!doctype html><meta charset=utf-8><title>ESP32-S31</title>"
		     "<body style=\"font:16px -apple-system,Helvetica,sans-serif;"
		     "margin:3em auto;max-width:34em;color:#1d1d1f\">"
		     "<h1 style=\"font-weight:600\">ESP32-S31 Linux</h1>"
		     "<p>Uptime: %ld s<br>Memory: %ld kB free of %ld kB<br>"
		     "Chip temperature: %ld.%ld C</p>"
		     "<p style=\"color:#6e6e73;font-size:13px\">%s</p></body>\n",
		     strtol(up, NULL, 10), meminfo(mem, "MemFree:"),
		     meminfo(mem, "MemTotal:"), mdeg / 1000, (mdeg % 1000) / 100,
		     ver);
	reply(fd, 200, "OK", "text/html", body, n, head);
}

static const char *mime(const char *path)
{
	static const char *const map[][2] = {
		{ ".html", "text/html" }, { ".htm", "text/html" },
		{ ".txt", "text/plain" }, { ".css", "text/css" },
		{ ".js", "text/javascript" }, { ".json", "application/json" },
		{ ".png", "image/png" }, { ".jpg", "image/jpeg" },
		{ ".svg", "image/svg+xml" }, { ".ico", "image/x-icon" },
	};
	const char *dot = strrchr(path, '.');
	size_t i;

	for (i = 0; dot && i < sizeof(map) / sizeof(map[0]); i++)
		if (!strcmp(dot, map[i][0]))
			return map[i][1];
	return "application/octet-stream";
}

static void serve(int fd)
{
	static char req[2048], path[2304], buf[8192];
	size_t got = 0;
	char *url, *end;
	struct stat st;
	int head, f;
	ssize_t n;

	while (got < sizeof(req) - 1) {
		n = read(fd, req + got, sizeof(req) - 1 - got);
		if (n <= 0)
			return;
		got += n;
		req[got] = 0;
		if (strstr(req, "\r\n\r\n") || strstr(req, "\n\n"))
			break;
	}
	head = !strncmp(req, "HEAD ", 5);
	if (!head && strncmp(req, "GET ", 4)) {
		fail(fd, 405, "Method Not Allowed", 0);
		return;
	}
	url = req + (head ? 5 : 4);
	end = strpbrk(url, " ?\r\n");
	if (!end || url[0] != '/') {
		fail(fd, 400, "Bad Request", head);
		return;
	}
	*end = 0;
	if (strstr(url, "..")) {
		fail(fd, 403, "Forbidden", head);
		return;
	}
	if (!strcmp(url, "/status")) {
		status(fd, head);
		return;
	}
	snprintf(path, sizeof(path), "%s%s", root, url);
	if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
		strncat(path, "/index.html", sizeof(path) - strlen(path) - 1);
		if (stat(path, &st) != 0 && !strcmp(url, "/")) {
			status(fd, head);
			return;
		}
	}
	f = open(path, O_RDONLY);
	if (f < 0 || fstat(f, &st) != 0 || !S_ISREG(st.st_mode)) {
		if (f >= 0)
			close(f);
		fail(fd, 404, "Not Found", head);
		return;
	}
	n = snprintf(buf, sizeof(buf),
		     "HTTP/1.0 200 OK\r\nContent-Type: %s\r\n"
		     "Content-Length: %lld\r\nConnection: close\r\n\r\n",
		     mime(path), (long long)st.st_size);
	if (send_all(fd, buf, n) == 0 && !head)
		while ((n = read(f, buf, sizeof(buf))) > 0)
			if (send_all(fd, buf, n) != 0)
				break;
	close(f);
}

int main(int argc, char **argv)
{
	int port = argc > 1 ? atoi(argv[1]) : 8080;
	struct sockaddr_in a = { .sin_family = AF_INET };
	struct timeval tv = { .tv_sec = 10 };
	int one = 1, s;

	if (argc > 2)
		root = argv[2];
	signal(SIGPIPE, SIG_IGN);
	s = socket(AF_INET, SOCK_STREAM, 0);
	a.sin_port = htons(port);
	a.sin_addr.s_addr = htonl(INADDR_ANY);
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 8)) {
		perror("s31httpd");
		return 1;
	}
	printf("s31httpd: port %d, directory %s\n", port, root);
	fflush(stdout);
	for (;;) {
		int c = accept(s, NULL, NULL);

		if (c < 0)
			continue;
		setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		serve(c);
		close(c);
	}
}
