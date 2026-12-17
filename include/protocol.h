#ifndef LP_PROTOCOL_H
#define LP_PROTOCOL_H

#include "agent.h"

enum lp_metric {
	LP_M_CPU,
	LP_M_MEMORY,
	LP_M_DISK,
	LP_M_SWAP,
	LP_M_NET_TX,
	LP_M_NET_RX,
	/* The fullest single disk when all disks count as one (schema 3 reports only). */
	LP_M_DISK_MAX,
	LP_M_COUNT,
};

struct lp_metrics {
	bool ok[LP_M_COUNT];
	double value[LP_M_COUNT];
};

struct lp_sample {
	int64_t end_ms;
	int64_t duration_ms;
	struct lp_metrics metrics;
};

struct lp_report {
	char boot_id[LP_UUID_LEN + 1];
	int64_t sequence;
	int64_t config_version;
	const char *trigger;
	const char *arch;
	const struct lp_sample *samples;
	size_t count;
	/*
	 * Schema 3 adds the fullest-disk column and its path. Sent only when all disks
	 * count as one, so a default agent keeps the schema 2 every server accepts.
	 */
	bool disk_overall;
	const char *disk_max_path;
};

/*
 * True when s is valid UTF-8 of at most max bytes with no control characters (nor
 * U+2028/U+2029): text the server accepts in names and paths.
 */
bool lp_clean_text(const char *s, size_t max);
/* Appends s as a JSON string; s must pass lp_clean_text. */
bool lp_json_string(char *buf, size_t cap, size_t *pos, const char *s);

/* Percentages (0..100) rather than byte rates. */
bool lp_metric_is_percent(int i);

bool lp_metric_present(const struct lp_metrics *m, int i);
const char *lp_metric_name(enum lp_metric m);
int lp_report_write(const struct lp_report *r, char *buf, size_t cap, size_t *len);

#endif
