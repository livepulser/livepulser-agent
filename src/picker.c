#include "picker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BOLD "\x1b[1m"
#define DIM "\x1b[2m"
#define REVERSE "\x1b[7m"
#define GREEN "\x1b[32m"
#define RESET "\x1b[0m"

#define TARGET_NONE (-1)
#define TARGET_BUTTONS (-2)

/* ---- focus model --------------------------------------------------------- */

static int total_items(const struct lp_picker *p)
{
	int n = 0;

	for (int g = 0; g < p->ngroups; g++)
		n += p->groups[g].count;
	return n;
}

static int index_of(const struct lp_picker *p, int group, int item)
{
	int n = 0;

	for (int g = 0; g < group; g++)
		n += p->groups[g].count;
	return n + item;
}

/* Finds the group and item of a focus index; false for the buttons. */
static bool locate(const struct lp_picker *p, int focus, int *group, int *item)
{
	for (int g = 0; g < p->ngroups; g++) {
		if (focus < p->groups[g].count) {
			*group = g;
			*item = focus;
			return true;
		}
		focus -= p->groups[g].count;
	}
	return false;
}

/* Sections: one per group, then Continue, then Cancel. */
static int section_of(const struct lp_picker *p, int focus)
{
	int g, i;

	if (locate(p, focus, &g, &i))
		return g;
	return p->ngroups + (focus - total_items(p));
}

static void focus_section(struct lp_picker *p, int section)
{
	int sections = p->ngroups + 2;

	section = ((section % sections) + sections) % sections;
	while (section < p->ngroups && p->groups[section].count == 0)
		section++;
	if (section < p->ngroups)
		p->focus = index_of(p, section, p->groups[section].selected);
	else
		p->focus = total_items(p) + (section - p->ngroups);
}

void lp_pick_init(struct lp_picker *p)
{
	for (int g = 0; g < p->ngroups; g++) {
		if (p->groups[g].selected < 0 || p->groups[g].selected >= p->groups[g].count)
			p->groups[g].selected = 0;
	}
	p->state = LP_PICK_RUNNING;
	p->top = 0;
	focus_section(p, 0);
	for (int r = 0; r < LP_PICK_ROWS; r++)
		p->row_target[r] = TARGET_NONE;
	memset(p->button_x, 0, sizeof p->button_x);
}

static void activate(struct lp_picker *p, bool advance)
{
	int n = total_items(p), g, i;

	if (locate(p, p->focus, &g, &i)) {
		p->groups[g].selected = i;
		if (advance)
			focus_section(p, g + 1);
	} else if (p->focus == n) {
		p->state = LP_PICK_DONE;
	} else {
		p->state = LP_PICK_CANCELLED;
	}
}

void lp_pick_feed(struct lp_picker *p, const struct lp_pick_event *ev)
{
	int n = total_items(p), cont = n, cancel = n + 1;

	switch (ev->key) {
	case LP_KEY_UP:
	case LP_KEY_WHEEL_UP:
		if (p->focus > 0)
			p->focus--;
		break;
	case LP_KEY_DOWN:
	case LP_KEY_WHEEL_DOWN:
		if (p->focus < cancel)
			p->focus++;
		break;
	case LP_KEY_LEFT:
		if (p->focus == cancel)
			p->focus = cont;
		break;
	case LP_KEY_RIGHT:
		if (p->focus == cont)
			p->focus = cancel;
		break;
	case LP_KEY_HOME:
		p->focus = 0;
		break;
	case LP_KEY_END:
		p->focus = n > 0 ? n - 1 : cont;
		break;
	case LP_KEY_TAB:
		focus_section(p, section_of(p, p->focus) + 1);
		break;
	case LP_KEY_BACKTAB:
		focus_section(p, section_of(p, p->focus) - 1);
		break;
	case LP_KEY_SPACE:
		activate(p, false);
		break;
	case LP_KEY_ENTER:
		activate(p, true);
		break;
	case LP_KEY_ESC:
		p->state = LP_PICK_CANCELLED;
		break;
	case LP_KEY_INTERRUPT:
		p->state = LP_PICK_INTERRUPTED;
		break;
	case LP_KEY_CLICK:
		if (ev->y < 0 || ev->y >= LP_PICK_ROWS)
			break;
		if (p->row_target[ev->y] >= 0) {
			p->focus = p->row_target[ev->y];
			activate(p, false);
		} else if (p->row_target[ev->y] == TARGET_BUTTONS) {
			for (int b = 0; b < 2; b++) {
				if (ev->x >= p->button_x[b][0] && ev->x < p->button_x[b][1]) {
					p->focus = n + b;
					activate(p, false);
				}
			}
		}
		break;
	default:
		break;
	}
	if (p->focus < 0)
		p->focus = 0;
	if (p->focus > cancel)
		p->focus = cancel;
}

/* ---- drawing ------------------------------------------------------------- */

struct out {
	char *buf;
	size_t cap;
	size_t len;
};

static void put(struct out *o, const char *s)
{
	size_t n = strlen(s);

	if (o->len + n >= o->cap)
		n = o->cap > o->len + 1 ? o->cap - o->len - 1 : 0;
	memcpy(o->buf + o->len, s, n);
	o->len += n;
	o->buf[o->len] = '\0';
}

static void pad(struct out *o, int n)
{
	while (n-- > 0)
		put(o, " ");
}

/* Display width, counting each UTF-8 character as one cell. */
static int width(const char *s)
{
	int w = 0;

	for (; *s; s++) {
		if (((unsigned char)*s & 0xc0) != 0x80)
			w++;
	}
	return w;
}

/* Writes s cut to at most w cells, ending in an ellipsis when cut; returns the cells used. */
static int put_fit(struct out *o, const char *s, int w, bool utf8)
{
	char tmp[LP_PICK_TEXT * 4];
	size_t i = 0;
	int cells = 0, keep;

	if (w <= 0)
		return 0;
	if (width(s) <= w) {
		put(o, s);
		return width(s);
	}
	keep = utf8 ? w - 1 : (w > 3 ? w - 3 : w);
	while (s[i] && i + 4 < sizeof tmp) {
		if (((unsigned char)s[i] & 0xc0) != 0x80) {
			if (cells == keep)
				break;
			cells++;
		}
		tmp[i] = s[i];
		i++;
	}
	tmp[i] = '\0';
	put(o, tmp);
	if (utf8) {
		put(o, "\xe2\x80\xa6");
		cells++;
	} else if (w > 3) {
		put(o, "...");
		cells += 3;
	}
	return cells;
}

/* Cells before an item's name: two spaces, the marker, a space. */
static int item_prefix(const struct lp_picker *p)
{
	return p->utf8 ? 4 : 6;
}

enum line_kind { L_TITLE, L_SUBTITLE, L_BLANK, L_GROUP, L_ITEM, L_BUTTONS };

struct line {
	enum line_kind kind;
	int group;
	int item;
};

struct columns {
	int name, detail, size, use;
};

static struct columns group_columns(const struct lp_picker *p, const struct lp_pick_group *gr)
{
	struct columns c = {0, 0, 0, 0};
	int fixed, room;

	for (int i = 0; i < gr->count; i++) {
		const struct lp_pick_item *it = &gr->items[i];
		if (width(it->name) > c.name)
			c.name = width(it->name);
		if (width(it->detail) > c.detail)
			c.detail = width(it->detail);
		if (width(it->size) > c.size)
			c.size = width(it->size);
		if (width(it->use) > c.use)
			c.use = width(it->use);
	}
	if (c.name > 28)
		c.name = 28;
	if (c.detail > 44)
		c.detail = 44;
	/* "  ● " + name + "  " + detail + "  " + size + "  " + use, kept inside the screen. */
	fixed = item_prefix(p) + 2 + (c.size ? c.size + 2 : 0) + (c.use ? c.use + 2 : 0);
	room = p->cols - 1 - fixed;
	if (c.name + c.detail > room) {
		c.detail = room - c.name;
		if (c.detail < 8) {
			c.detail = room > 16 ? 8 : room / 2;
			c.name = room - c.detail;
		}
	}
	if (c.name < 1)
		c.name = 1;
	if (c.detail < 0)
		c.detail = 0;
	return c;
}

static void draw_item(struct out *o, const struct lp_picker *p, int g, int i, bool focused)
{
	const struct lp_pick_group *gr = &p->groups[g];
	const struct lp_pick_item *it = &gr->items[i];
	struct columns c = group_columns(p, gr);
	bool chosen = gr->selected == i;
	int pre = item_prefix(p), cells = pre;

	if (focused)
		put(o, REVERSE);
	put(o, "  ");
	if (!focused && chosen) {
		if (p->color)
			put(o, GREEN);
		put(o, BOLD);
	} else if (!focused) {
		put(o, DIM);
	}
	if (p->utf8)
		put(o, chosen ? "\xe2\x97\x8f" : "\xe2\x97\x8b");
	else
		put(o, chosen ? "(*)" : "( )");
	if (!focused)
		put(o, RESET);
	put(o, " ");
	if (chosen && !focused)
		put(o, BOLD);
	cells += put_fit(o, it->name, c.name, p->utf8);
	if (chosen && !focused)
		put(o, RESET);
	pad(o, pre + c.name - cells);
	cells = pre + c.name;
	if (c.detail > 0) {
		pad(o, 2);
		if (!focused)
			put(o, DIM);
		cells += 2 + put_fit(o, it->detail, c.detail, p->utf8);
		if (!focused)
			put(o, RESET);
		pad(o, pre + c.name + 2 + c.detail - cells);
		cells = pre + c.name + 2 + c.detail;
	}
	if (c.size) {
		pad(o, 2 + c.size - width(it->size));
		put(o, it->size);
		cells += 2 + c.size;
	}
	if (c.use) {
		pad(o, 2 + c.use - width(it->use));
		put(o, it->use);
		cells += 2 + c.use;
	}
	if (focused) {
		pad(o, p->cols - 1 - cells);
		put(o, RESET);
	}
}

static void draw_button(struct out *o, const struct lp_picker *p, const char *label, bool focused, bool primary)
{
	if (focused)
		put(o, REVERSE);
	else if (primary)
		put(o, BOLD);
	put(o, "[ ");
	put(o, label);
	put(o, " ]");
	if (focused || primary)
		put(o, RESET);
	(void)p;
}

static void draw_footer(struct out *o, const struct lp_picker *p)
{
	const char *keys = p->utf8 ? " \xe2\x86\x91\xe2\x86\x93 Move   Space Choose   Tab Next   Enter Confirm   Esc Cancel   Mouse: click"
				   : " Up/Down Move   Space Choose   Tab Next   Enter Confirm   Esc Cancel   Mouse: click";
	put(o, DIM);
	put_fit(o, keys, p->cols - 1, p->utf8);
	put(o, RESET);
}

size_t lp_pick_render(struct lp_picker *p, char *buf, size_t cap)
{
	struct line lines[LP_PICK_GROUPS * (LP_PICK_ITEMS + 2) + 8];
	struct out o = {buf, cap, 0};
	int nlines = 0, focus_line = 0, focus_top, avail, rows, n = total_items(p);

	if (cap == 0)
		return 0;
	buf[0] = '\0';
	rows = p->rows < LP_PICK_ROWS ? p->rows : LP_PICK_ROWS;
	for (int r = 0; r < LP_PICK_ROWS; r++)
		p->row_target[r] = TARGET_NONE;
	put(&o, RESET "\x1b[H");
	if (rows < 6 || p->cols < 32) {
		put(&o, "Make the window larger to choose.\x1b[K\x1b[J");
		return o.len;
	}

	lines[nlines++] = (struct line){L_TITLE, 0, 0};
	if (p->subtitle[0])
		lines[nlines++] = (struct line){L_SUBTITLE, 0, 0};
	lines[nlines++] = (struct line){L_BLANK, 0, 0};
	for (int g = 0; g < p->ngroups; g++) {
		lines[nlines++] = (struct line){L_GROUP, g, 0};
		for (int i = 0; i < p->groups[g].count; i++) {
			if (index_of(p, g, i) == p->focus)
				focus_line = nlines;
			lines[nlines++] = (struct line){L_ITEM, g, i};
		}
		lines[nlines++] = (struct line){L_BLANK, 0, 0};
	}
	if (p->focus >= n)
		focus_line = nlines;
	lines[nlines++] = (struct line){L_BUTTONS, 0, 0};

	/* Keep the focused line, and the heading above a group's first item, in view. */
	avail = rows - 1;
	focus_top = focus_line > 0 && lines[focus_line - 1].kind == L_GROUP ? focus_line - 1 : focus_line;
	if (focus_top < p->top)
		p->top = focus_top;
	if (focus_line >= p->top + avail)
		p->top = focus_line - avail + 1;
	if (p->top > nlines - avail)
		p->top = nlines - avail;
	if (p->top < 0)
		p->top = 0;

	for (int row = 0; row < avail; row++) {
		int l = p->top + row;
		put(&o, RESET);
		if (l < nlines) {
			const struct line *ln = &lines[l];
			switch (ln->kind) {
			case L_TITLE:
				put(&o, " " BOLD);
				put_fit(&o, p->title, p->cols - 2, p->utf8);
				put(&o, RESET);
				break;
			case L_SUBTITLE:
				put(&o, " ");
				put_fit(&o, p->subtitle, p->cols - 2, p->utf8);
				break;
			case L_GROUP: {
				const struct lp_pick_group *gr = &p->groups[ln->group];
				int used = 1 + width(gr->title);
				put(&o, " " BOLD);
				put(&o, gr->title);
				put(&o, RESET);
				if (gr->hint[0] && p->cols - 1 - used > 12) {
					put(&o, "   " DIM);
					put_fit(&o, gr->hint, p->cols - 1 - used - 3, p->utf8);
					put(&o, RESET);
				}
				break;
			}
			case L_ITEM:
				draw_item(&o, p, ln->group, ln->item, index_of(p, ln->group, ln->item) == p->focus);
				p->row_target[row] = index_of(p, ln->group, ln->item);
				break;
			case L_BUTTONS:
				put(&o, "  ");
				p->button_x[0][0] = 2;
				p->button_x[0][1] = 2 + 12;
				draw_button(&o, p, "Continue", p->focus == n, true);
				put(&o, "   ");
				p->button_x[1][0] = 2 + 12 + 3;
				p->button_x[1][1] = 2 + 12 + 3 + 10;
				draw_button(&o, p, "Cancel", p->focus == n + 1, false);
				p->row_target[row] = TARGET_BUTTONS;
				break;
			case L_BLANK:
				break;
			}
		}
		put(&o, RESET "\x1b[K\r\n");
	}
	draw_footer(&o, p);
	put(&o, "\x1b[K");
	return o.len;
}

/* ---- input --------------------------------------------------------------- */

static int read_int(const unsigned char **s, const unsigned char *end)
{
	int v = 0;

	while (*s < end && **s >= '0' && **s <= '9') {
		if (v < 100000)
			v = v * 10 + (**s - '0');
		(*s)++;
	}
	return v;
}

size_t lp_pick_decode(const char *in, size_t len, bool final, struct lp_pick_event *ev)
{
	const unsigned char *s = (const unsigned char *)in;
	size_t i;

	ev->key = LP_KEY_NONE;
	ev->x = ev->y = 0;
	if (len == 0)
		return 0;
	switch (s[0]) {
	case '\r':
	case '\n':
		ev->key = LP_KEY_ENTER;
		return 1;
	case '\t':
		ev->key = LP_KEY_TAB;
		return 1;
	case ' ':
		ev->key = LP_KEY_SPACE;
		return 1;
	case 'j':
		ev->key = LP_KEY_DOWN;
		return 1;
	case 'k':
		ev->key = LP_KEY_UP;
		return 1;
	case 'q':
	case 'Q':
	case 0x04: /* Ctrl-D */
		ev->key = LP_KEY_ESC;
		return 1;
	case 0x03: /* Ctrl-C */
		ev->key = LP_KEY_INTERRUPT;
		return 1;
	case 0x1b:
		break;
	default:
		return 1;
	}
	if (len == 1) {
		if (!final)
			return 0;
		ev->key = LP_KEY_ESC;
		return 1;
	}
	if (s[1] == 'O') { /* application cursor keys */
		if (len < 3)
			return final ? (ev->key = LP_KEY_ESC, 1) : 0;
		switch (s[2]) {
		case 'A': ev->key = LP_KEY_UP; break;
		case 'B': ev->key = LP_KEY_DOWN; break;
		case 'C': ev->key = LP_KEY_RIGHT; break;
		case 'D': ev->key = LP_KEY_LEFT; break;
		case 'H': ev->key = LP_KEY_HOME; break;
		case 'F': ev->key = LP_KEY_END; break;
		default: break;
		}
		return 3;
	}
	if (s[1] != '[') {
		ev->key = LP_KEY_ESC;
		return 1;
	}
	if (len >= 3 && s[2] == 'M') {
		/* X10 mouse: ESC [ M then button, x and y, each as a byte plus 32. Terminals that
		 * ignore the SGR request send this; its three bytes must never read as keys. */
		int b, x, y;
		if (len < 6)
			return final ? len : 0;
		b = s[3] - 32;
		x = s[4] - 32;
		y = s[5] - 32;
		if (b & 64)
			ev->key = (b & 1) ? LP_KEY_WHEEL_DOWN : LP_KEY_WHEEL_UP;
		else if (!(b & 32) && (b & 3) == 0 && x > 0 && y > 0) {
			ev->key = LP_KEY_CLICK;
			ev->x = x - 1;
			ev->y = y - 1;
		}
		return 6;
	}
	for (i = 2; i < len && s[i] >= 0x30 && s[i] <= 0x3f; i++)
		;
	for (; i < len && s[i] >= 0x20 && s[i] <= 0x2f; i++)
		;
	if (i >= len)
		return final ? len : 0;
	if (s[i] < 0x40 || s[i] > 0x7e)
		return i; /* not a control sequence: drop what came before */

	if (s[2] == '<') { /* SGR mouse: ESC [ < button ; x ; y M (press) or m (release) */
		const unsigned char *p = s + 3, *end = s + i;
		int b = read_int(&p, end), x = 0, y = 0;
		if (p < end && *p == ';') {
			p++;
			x = read_int(&p, end);
		}
		if (p < end && *p == ';') {
			p++;
			y = read_int(&p, end);
		}
		if (s[i] == 'M' && (b & 64))
			ev->key = (b & 1) ? LP_KEY_WHEEL_DOWN : LP_KEY_WHEEL_UP;
		else if (s[i] == 'M' && !(b & 32) && (b & 3) == 0 && x > 0 && y > 0) {
			ev->key = LP_KEY_CLICK;
			ev->x = x - 1;
			ev->y = y - 1;
		}
		return i + 1;
	}
	switch (s[i]) {
	case 'A': ev->key = LP_KEY_UP; break;
	case 'B': ev->key = LP_KEY_DOWN; break;
	case 'C': ev->key = LP_KEY_RIGHT; break;
	case 'D': ev->key = LP_KEY_LEFT; break;
	case 'H': ev->key = LP_KEY_HOME; break;
	case 'F': ev->key = LP_KEY_END; break;
	case 'Z': ev->key = LP_KEY_BACKTAB; break;
	case '~': {
		const unsigned char *p = s + 2;
		int code = read_int(&p, s + i);
		if (code == 1 || code == 7)
			ev->key = LP_KEY_HOME;
		else if (code == 4 || code == 8)
			ev->key = LP_KEY_END;
		break;
	}
	default:
		break;
	}
	return i + 1;
}

/* ---- running ------------------------------------------------------------- */

int lp_pick_run(struct lp_picker *p, char *err, size_t errlen)
{
	static char frame[LP_PICK_ROWS * 1600];
	const char *no_color = getenv("NO_COLOR");
	struct lp_term *t;
	int rows = 0, cols = 0;
	bool dirty = true;

	if (lp_term_open(&t, err, errlen) != 0)
		return -1;
	p->utf8 = lp_term_utf8();
	p->color = !(no_color && *no_color);
	lp_pick_init(p);
	while (p->state == LP_PICK_RUNNING) {
		struct lp_pick_event ev;
		int r, c, rc;

		lp_term_size(t, &r, &c);
		if (c > 400)
			c = 400;
		if (r != rows || c != cols) {
			rows = r;
			cols = c;
			dirty = true;
		}
		if (dirty) {
			p->rows = rows;
			p->cols = cols;
			if (lp_term_write(t, frame, lp_pick_render(p, frame, sizeof frame)) != 0) {
				p->state = LP_PICK_INTERRUPTED;
				break;
			}
			dirty = false;
		}
		rc = lp_term_read(t, &ev, 250);
		if (rc < 0) {
			p->state = LP_PICK_INTERRUPTED;
		} else if (rc > 0) {
			lp_pick_feed(p, &ev);
			dirty = true;
		}
	}
	lp_term_close(t);
	return 0;
}
