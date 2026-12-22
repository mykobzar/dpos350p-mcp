/* R4-zh: "device on the PC" for radio_pc.py checks — the real link.c + proto.c (copy of the core) behind the fake ESP, the PC
 * connects over TCP to 127.0.0.1 (loopback only; like the ESP module: the first line "DPOSAUTH …" is discarded).
 * Imitates the app: gradient frame, state text, UNMUTE guard (903,524 112×64 = btn[8] of RADIO, while audio=OFF), a touch draws
 * a white 5×5 square, REBOOT → "exit=requested" in the state. Prints "LISTEN port" and runs until stopped. */
#define _DEFAULT_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>
#include "fake.h"
#include "hwhost.h"

static char st[512];
static int touches, lastx = -1, lasty = -1, exit_req;

static void status_text(void)
{
	snprintf(st, sizeof st, "app=RADIO sim\nstate=PLAY\nf_khz=101700\naudio=OFF\ntouches=%d\nlast=%d,%d\nexit=%s\n", touches,
	         lastx, lasty, exit_req ? "requested" : "no");
	link_set_status(st, (u32)strlen(st));
}

int main(int argc, char **argv)
{
	int ls, cs = -1, one = 1, conn_id = 0, authed = 0;
	struct sockaddr_in a = { 0 };
	socklen_t al = sizeof a;
	static uint8_t b[1 << 16];

	fh_realtime = 1;
	for (int y = 0; y < 600; y++)
		for (int x = 0; x < 1022; x++)
			fh_fb[y][x] = (uint16_t)((x * 31 / 1021) << 11 | (y * 63 / 599) << 5 | 15);
	link_init();
	status_text();
	link_guard(0, 903, 524, 112, 64);            /* audio=OFF: the UNMUTE button is guarded */
	ls = socket(AF_INET, SOCK_STREAM, 0);
	setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	a.sin_port = htons(argc > 1 ? (uint16_t)atoi(argv[1]) : 0);
	if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) {
		perror("bind");
		return 1;
	}
	getsockname(ls, (struct sockaddr *)&a, &al);
	fcntl(ls, F_SETFL, O_NONBLOCK);
	printf("LISTEN %d\n", ntohs(a.sin_port));
	fflush(stdout);
	for (;;) {
		int c = accept(ls, 0, 0), x, y, ev;
		ssize_t n;
		size_t k;

		if (c >= 0) {                            /* a new client displaces the previous one (like the ESP module) */
			if (cs >= 0)
				close(cs);
			cs = c;
			fcntl(cs, F_SETFL, O_NONBLOCK);
			setsockopt(cs, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
			fe_connect((uint32_t)++conn_id);
			authed = 0;
		}
		if (cs >= 0) {
			n = recv(cs, b, sizeof b, 0);
			if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
				close(cs);
				cs = -1;
				fe_connect(0);
			} else if (n > 0) {
				size_t off = 0;
				if (!authed && n >= 9 && !memcmp(b, "DPOSAUTH ", 9)) {
					while (off < (size_t)n && b[off] != '\n')
						off++;
					off++;
				}
				authed = 1;
				if (off < (size_t)n)
					fe_pc_send(b + off, (size_t)n - off);
			}
		}
		link_poll(2000);
		while ((k = fe_pc_recv(b, sizeof b)) > 0)
			if (cs >= 0)
				for (size_t o = 0; o < k;) {
					ssize_t w = send(cs, b + o, k - o, MSG_NOSIGNAL);
					if (w > 0)
						o += (size_t)w;
					else if (w < 0 && errno != EAGAIN)
						break;
				}
		while (link_take_touch(&x, &y, &ev)) {
			if (!(ev & LINK_EV_DOWN))
				continue;
			touches++;
			lastx = x;
			lasty = y;
			for (int j = 0; j < 5; j++)
				for (int i = 0; i < 5; i++)
					if (y + j < 600 && x + i < 1022)
						fh_fb[y + j][x + i] = 0xffff;
			status_text();
		}
		if (link_take_reboot()) {
			exit_req = 1;
			status_text();
		}
		usleep(300);
	}
}
