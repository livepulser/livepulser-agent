#include "picker.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

/* Alternate screen, hidden cursor, mouse clicks and the wheel reported as SGR sequences. */
#define ENTER_SCREEN "\x1b[?1049h\x1b[?25l\x1b[?1000h\x1b[?1006h"
#define LEAVE_SCREEN "\x1b[?1006l\x1b[?1000l\x1b[0m\x1b[?25h\x1b[?1049l"

struct lp_term {
	int fd;
	struct termios saved;
	char in[256];
	size_t len;
};

static struct lp_term the_term;
static volatile sig_atomic_t got_signal;
static struct sigaction old_term, old_hup, old_int;

static void on_signal(int sig)
{
	got_signal = sig;
}

static void write_all(int fd, const char *s, size_t n)
{
	while (n > 0) {
		ssize_t w = write(fd, s, n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return;
		s += w;
		n -= (size_t)w;
	}
}

bool lp_term_utf8(void)
{
	const char *vars[] = {"LC_ALL", "LC_CTYPE", "LANG"};

	for (size_t i = 0; i < 3; i++) {
		const char *v = getenv(vars[i]);
		if (v && *v)
			return strstr(v, "UTF-8") || strstr(v, "utf-8") || strstr(v, "UTF8") || strstr(v, "utf8");
	}
	return false;
}

int lp_term_open(struct lp_term **out, char *err, size_t errlen)
{
	struct lp_term *t = &the_term;
	struct termios raw;
	struct sigaction sa;

	memset(t, 0, sizeof *t);
	t->fd = open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (t->fd < 0 || !isatty(t->fd) || tcgetattr(t->fd, &t->saved) != 0) {
		snprintf(err, errlen, "no interactive terminal");
		if (t->fd >= 0)
			close(t->fd);
		return -1;
	}
	raw = t->saved;
	raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
	raw.c_oflag &= ~(tcflag_t)OPOST;
	raw.c_cflag |= CS8;
	raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(t->fd, TCSAFLUSH, &raw) != 0) {
		snprintf(err, errlen, "cannot set up the terminal: %s", strerror(errno));
		close(t->fd);
		return -1;
	}
	/* Leave the screen as it was when killed or hung up; Ctrl-C arrives as a key. */
	got_signal = 0;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, &old_term);
	sigaction(SIGHUP, &sa, &old_hup);
	sigaction(SIGINT, &sa, &old_int);
	write_all(t->fd, ENTER_SCREEN, strlen(ENTER_SCREEN));
	*out = t;
	return 0;
}

void lp_term_close(struct lp_term *t)
{
	write_all(t->fd, LEAVE_SCREEN, strlen(LEAVE_SCREEN));
	tcsetattr(t->fd, TCSAFLUSH, &t->saved);
	sigaction(SIGTERM, &old_term, NULL);
	sigaction(SIGHUP, &old_hup, NULL);
	sigaction(SIGINT, &old_int, NULL);
	close(t->fd);
}

void lp_term_size(struct lp_term *t, int *rows, int *cols)
{
	struct winsize ws;

	if (ioctl(t->fd, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0 && ws.ws_col > 0) {
		*rows = ws.ws_row;
		*cols = ws.ws_col;
	} else {
		*rows = 24;
		*cols = 80;
	}
}

int lp_term_write(struct lp_term *t, const char *buf, size_t len)
{
	while (len > 0) {
		ssize_t w = write(t->fd, buf, len);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return -1;
		buf += w;
		len -= (size_t)w;
	}
	return 0;
}

/* Reads what is waiting, waiting up to timeout_ms for the first byte. select(), not
 * poll(): macOS's poll() does not work on terminal devices. */
static int fill(struct lp_term *t, int timeout_ms)
{
	struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
	fd_set set;
	ssize_t n;
	int rc;

	if (t->len == sizeof t->in)
		t->len = 0; /* a sequence too long to be anything we know */
	FD_ZERO(&set);
	FD_SET(t->fd, &set);
	rc = select(t->fd + 1, &set, NULL, NULL, &tv);
	if (rc < 0)
		return errno == EINTR ? 0 : -1;
	if (rc == 0)
		return 0;
	n = read(t->fd, t->in + t->len, sizeof t->in - t->len);
	if (n < 0)
		return errno == EINTR || errno == EAGAIN ? 0 : -1;
	if (n == 0)
		return -1;
	t->len += (size_t)n;
	return 1;
}

int lp_term_read(struct lp_term *t, struct lp_pick_event *ev, int timeout_ms)
{
	for (;;) {
		size_t used;
		int rc;

		if (got_signal) {
			ev->key = LP_KEY_INTERRUPT;
			return 1;
		}
		if (t->len > 0) {
			used = lp_pick_decode(t->in, t->len, false, ev);
			if (used == 0) {
				/* Part of a sequence: give the rest a moment, else take it as it is. */
				rc = fill(t, 40);
				if (rc < 0)
					return -1;
				if (rc == 0)
					used = lp_pick_decode(t->in, t->len, true, ev);
				else
					continue;
			}
			memmove(t->in, t->in + used, t->len - used);
			t->len -= used;
			if (ev->key != LP_KEY_NONE)
				return 1;
			continue;
		}
		rc = fill(t, timeout_ms);
		if (rc <= 0)
			return got_signal ? (ev->key = LP_KEY_INTERRUPT, 1) : rc;
	}
}
