#include "picker.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#ifndef DISABLE_NEWLINE_AUTO_RETURN
#define DISABLE_NEWLINE_AUTO_RETURN 0x0008
#endif

#define ENTER_SCREEN "\x1b[?1049h\x1b[?25l"
#define LEAVE_SCREEN "\x1b[0m\x1b[?25h\x1b[?1049l"

/*
 * Keys and the mouse come through ReadConsoleInput, which both the classic
 * console and Windows Terminal support; drawing uses VT sequences (Windows 10+).
 */
struct lp_term {
	HANDLE in;
	HANDLE out;
	DWORD in_mode;
	DWORD out_mode;
	UINT codepage;
};

static struct lp_term the_term;

bool lp_term_utf8(void)
{
	return true; /* the output code page is set to UTF-8 while the picker runs */
}

static void write_all(HANDLE h, const char *s, size_t n)
{
	while (n > 0) {
		DWORD w = 0;
		if (!WriteFile(h, s, (DWORD)(n > 65536 ? 65536 : n), &w, NULL) || w == 0)
			return;
		s += w;
		n -= w;
	}
}

int lp_term_open(struct lp_term **out, char *err, size_t errlen)
{
	struct lp_term *t = &the_term;

	memset(t, 0, sizeof *t);
	t->in = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
			    OPEN_EXISTING, 0, NULL);
	t->out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
			     OPEN_EXISTING, 0, NULL);
	if (t->in == INVALID_HANDLE_VALUE || t->out == INVALID_HANDLE_VALUE || !GetConsoleMode(t->in, &t->in_mode) ||
	    !GetConsoleMode(t->out, &t->out_mode)) {
		snprintf(err, errlen, "no interactive console");
		goto fail;
	}
	if (!SetConsoleMode(t->out, t->out_mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING |
					    DISABLE_NEWLINE_AUTO_RETURN)) {
		snprintf(err, errlen, "this console cannot show the chooser (it needs Windows 10 or later)");
		goto fail;
	}
	/* No quick edit (a click would select text), no line input, Ctrl-C as a key. */
	if (!SetConsoleMode(t->in, ENABLE_EXTENDED_FLAGS | ENABLE_MOUSE_INPUT | ENABLE_WINDOW_INPUT)) {
		SetConsoleMode(t->out, t->out_mode);
		snprintf(err, errlen, "cannot set up the console");
		goto fail;
	}
	t->codepage = GetConsoleOutputCP();
	SetConsoleOutputCP(CP_UTF8);
	write_all(t->out, ENTER_SCREEN, strlen(ENTER_SCREEN));
	*out = t;
	return 0;
fail:
	if (t->in != INVALID_HANDLE_VALUE)
		CloseHandle(t->in);
	if (t->out != INVALID_HANDLE_VALUE)
		CloseHandle(t->out);
	return -1;
}

void lp_term_close(struct lp_term *t)
{
	write_all(t->out, LEAVE_SCREEN, strlen(LEAVE_SCREEN));
	if (t->codepage)
		SetConsoleOutputCP(t->codepage);
	SetConsoleMode(t->in, t->in_mode);
	SetConsoleMode(t->out, t->out_mode);
	CloseHandle(t->in);
	CloseHandle(t->out);
}

static bool window(struct lp_term *t, SMALL_RECT *r)
{
	CONSOLE_SCREEN_BUFFER_INFO info;

	if (!GetConsoleScreenBufferInfo(t->out, &info))
		return false;
	*r = info.srWindow;
	return true;
}

void lp_term_size(struct lp_term *t, int *rows, int *cols)
{
	SMALL_RECT r;

	if (window(t, &r) && r.Bottom >= r.Top && r.Right >= r.Left) {
		*rows = r.Bottom - r.Top + 1;
		*cols = r.Right - r.Left + 1;
	} else {
		*rows = 25;
		*cols = 80;
	}
}

int lp_term_write(struct lp_term *t, const char *buf, size_t len)
{
	while (len > 0) {
		DWORD w = 0;
		if (!WriteFile(t->out, buf, (DWORD)(len > 65536 ? 65536 : len), &w, NULL) || w == 0)
			return -1;
		buf += w;
		len -= w;
	}
	return 0;
}

static enum lp_pick_key key_of(const KEY_EVENT_RECORD *k)
{
	bool shift = (k->dwControlKeyState & SHIFT_PRESSED) != 0;

	switch (k->wVirtualKeyCode) {
	case VK_UP: return LP_KEY_UP;
	case VK_DOWN: return LP_KEY_DOWN;
	case VK_LEFT: return LP_KEY_LEFT;
	case VK_RIGHT: return LP_KEY_RIGHT;
	case VK_HOME: return LP_KEY_HOME;
	case VK_END: return LP_KEY_END;
	case VK_TAB: return shift ? LP_KEY_BACKTAB : LP_KEY_TAB;
	case VK_RETURN: return LP_KEY_ENTER;
	case VK_SPACE: return LP_KEY_SPACE;
	case VK_ESCAPE: return LP_KEY_ESC;
	default: break;
	}
	switch (k->uChar.UnicodeChar) {
	case 3: return LP_KEY_INTERRUPT; /* Ctrl-C */
	case 'j': return LP_KEY_DOWN;
	case 'k': return LP_KEY_UP;
	case 'q':
	case 'Q': return LP_KEY_ESC;
	default: return LP_KEY_NONE;
	}
}

int lp_term_read(struct lp_term *t, struct lp_pick_event *ev, int timeout_ms)
{
	DWORD start = GetTickCount();

	for (;;) {
		DWORD elapsed = GetTickCount() - start, wait, n = 0;
		INPUT_RECORD rec;

		if ((int)elapsed >= timeout_ms)
			return 0;
		wait = (DWORD)timeout_ms - elapsed;
		switch (WaitForSingleObject(t->in, wait)) {
		case WAIT_OBJECT_0:
			break;
		case WAIT_TIMEOUT:
			return 0;
		default:
			return -1;
		}
		if (!ReadConsoleInputW(t->in, &rec, 1, &n))
			return -1;
		if (n == 0)
			continue;
		memset(ev, 0, sizeof *ev);
		if (rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown) {
			ev->key = key_of(&rec.Event.KeyEvent);
		} else if (rec.EventType == MOUSE_EVENT) {
			const MOUSE_EVENT_RECORD *m = &rec.Event.MouseEvent;
			SMALL_RECT r = {0, 0, 0, 0};
			window(t, &r);
			if (m->dwEventFlags == MOUSE_WHEELED) {
				ev->key = (SHORT)HIWORD(m->dwButtonState) > 0 ? LP_KEY_WHEEL_UP : LP_KEY_WHEEL_DOWN;
			} else if (m->dwEventFlags == 0 && (m->dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED)) {
				ev->key = LP_KEY_CLICK;
				ev->x = m->dwMousePosition.X - r.Left;
				ev->y = m->dwMousePosition.Y - r.Top;
			}
		} else if (rec.EventType == WINDOW_BUFFER_SIZE_EVENT) {
			ev->key = LP_KEY_RESIZE;
		}
		if (ev->key != LP_KEY_NONE)
			return 1;
	}
}
