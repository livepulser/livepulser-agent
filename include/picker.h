#ifndef LP_PICKER_H
#define LP_PICKER_H

#include <stdbool.h>
#include <stddef.h>

#include "agent.h"

/*
 * A full-screen chooser in the terminal, in the style of htop: one or more groups
 * of options, one chosen per group, worked with the keyboard or the mouse.
 * The model and drawing here are plain functions; term_*.c talks to the terminal.
 */

#define LP_PICK_GROUPS 2
#define LP_PICK_ITEMS 40
#define LP_PICK_TEXT 96
#define LP_PICK_ROWS 256

struct lp_pick_item {
	char name[LP_PICK_TEXT];   /* first column */
	char detail[LP_PICK_TEXT]; /* second column */
	char size[16];             /* right-aligned, may be empty */
	char use[24];              /* right-aligned, may be empty; fits "-2147483648 connected" */
	char value[LP_DISK_PATH_SIZE]; /* what choosing it means: a whole disk path, never cut */
};

struct lp_pick_group {
	char title[32];
	char hint[LP_PICK_TEXT];
	struct lp_pick_item items[LP_PICK_ITEMS];
	int count;
	int selected;
};

enum lp_pick_key {
	LP_KEY_NONE,
	LP_KEY_UP,
	LP_KEY_DOWN,
	LP_KEY_LEFT,
	LP_KEY_RIGHT,
	LP_KEY_HOME,
	LP_KEY_END,
	LP_KEY_TAB,
	LP_KEY_BACKTAB,
	LP_KEY_SPACE,
	LP_KEY_ENTER,
	LP_KEY_ESC,
	LP_KEY_INTERRUPT,
	LP_KEY_CLICK,
	LP_KEY_WHEEL_UP,
	LP_KEY_WHEEL_DOWN,
	LP_KEY_RESIZE,
};

struct lp_pick_event {
	enum lp_pick_key key;
	int x; /* 0-based cell of a click */
	int y;
};

enum lp_pick_state {
	LP_PICK_RUNNING,
	LP_PICK_DONE,
	LP_PICK_CANCELLED,
	LP_PICK_INTERRUPTED,
};

struct lp_picker {
	char title[LP_PICK_TEXT];
	char subtitle[LP_PICK_TEXT];
	struct lp_pick_group groups[LP_PICK_GROUPS];
	int ngroups;
	bool utf8;
	bool color;
	int rows;
	int cols;
	enum lp_pick_state state;
	/* Internal: focus, scrolling and what each screen row holds for clicks. */
	int focus;
	int top;
	int row_target[LP_PICK_ROWS];
	int button_x[2][2];
};

/* Call after filling the groups: focuses the first group's chosen item. */
void lp_pick_init(struct lp_picker *p);
void lp_pick_feed(struct lp_picker *p, const struct lp_pick_event *ev);
/* Draws the whole screen for p->rows x p->cols; returns the bytes written. */
size_t lp_pick_render(struct lp_picker *p, char *buf, size_t cap);
/* Decodes terminal input (keys, SGR mouse reports). Returns the bytes used, 0 when
 * more input is needed to tell what it is. A lone ESC is only a key once `final`. */
size_t lp_pick_decode(const char *in, size_t len, bool final, struct lp_pick_event *ev);

/* Shows the picker on the terminal until it is done. Returns -1 without a terminal. */
int lp_pick_run(struct lp_picker *p, char *err, size_t errlen);

/* Terminal access, once per platform (term_posix.c, term_windows.c). */
struct lp_term;
int lp_term_open(struct lp_term **out, char *err, size_t errlen);
void lp_term_close(struct lp_term *t);
void lp_term_size(struct lp_term *t, int *rows, int *cols);
int lp_term_write(struct lp_term *t, const char *buf, size_t len);
/* Waits up to timeout_ms for one event: 1 with an event, 0 on timeout, -1 when the terminal is gone. */
int lp_term_read(struct lp_term *t, struct lp_pick_event *ev, int timeout_ms);
bool lp_term_utf8(void);

#endif
