#include "protocol.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "config.h"
#include "platform.h"

const char *lp_metric_name(enum lp_metric m)
{
	return lp_metric_names[m];
}

static bool append(char *buf, size_t cap, size_t *pos, const char *fmt, ...) __attribute__((format(printf, 4, 5)));

static bool append(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (*pos >= cap)
		return false;
	va_start(ap, fmt);
	n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n >= cap - *pos)
		return false;
	*pos += (size_t)n;
	return true;
}

bool lp_clean_text(const char *s, size_t max)
{
	const unsigned char *p = (const unsigned char *)s;
	size_t len = strlen(s);

	if (len > max)
		return false;
	while (*p) {
		unsigned c = *p;
		int extra;
		unsigned cp;
		if (c < 0x20 || c == 0x7f)
			return false;
		if (c < 0x80) {
			p++;
			continue;
		}
		if (c >= 0xc2 && c <= 0xdf) {
			extra = 1;
			cp = c & 0x1f;
		} else if (c >= 0xe0 && c <= 0xef) {
			extra = 2;
			cp = c & 0x0f;
		} else if (c >= 0xf0 && c <= 0xf4) {
			extra = 3;
			cp = c & 0x07;
		} else {
			return false;
		}
		for (int i = 1; i <= extra; i++) {
			if ((p[i] & 0xc0) != 0x80)
				return false;
			cp = (cp << 6) | (p[i] & 0x3f);
		}
		/* Overlong forms, surrogates, past U+10FFFF, C1 controls, line/paragraph separators. */
		if ((extra == 2 && cp < 0x800) || (extra == 3 && (cp < 0x10000 || cp > 0x10ffff)) ||
		    (cp >= 0xd800 && cp <= 0xdfff) || (cp >= 0x80 && cp <= 0x9f) || cp == 0x2028 || cp == 0x2029)
			return false;
		p += extra + 1;
	}
	return true;
}

bool lp_json_string(char *buf, size_t cap, size_t *pos, const char *s)
{
	if (!append(buf, cap, pos, "\""))
		return false;
	for (; *s; s++) {
		if ((*s == '"' || *s == '\\') ? !append(buf, cap, pos, "\\%c", *s) : !append(buf, cap, pos, "%c", *s))
			return false;
	}
	return append(buf, cap, pos, "\"");
}

bool lp_metric_is_percent(int i)
{
	return i != LP_M_NET_TX && i != LP_M_NET_RX;
}

bool lp_metric_present(const struct lp_metrics *m, int i)
{
	double limit = lp_metric_is_percent(i) ? 100.0 : 1e12;

	return m->ok[i] && isfinite(m->value[i]) && m->value[i] >= 0 && m->value[i] <= limit;
}

/*
 * Samples are written as [end_offset_ms, duration_ms, metrics...] relative to the
 * first sample's start. The process never calls setlocale(), so printf uses '.'.
 */
int lp_report_write(const struct lp_report *r, char *buf, size_t cap, size_t *len)
{
	size_t pos = 0;
	int64_t start;
	bool ok, v3 = r->disk_overall;
	int columns;

	if (r->count == 0 || r->count > LP_MAX_SAMPLES || r->sequence < 1 || r->sequence > LP_MAX_SEQUENCE ||
	    r->config_version < 1 || strlen(r->arch) > 32)
		return -1;
	/* A batch measured partly with all disks as one still needs the extra column. */
	for (size_t n = 0; !v3 && n < r->count; n++)
		v3 = lp_metric_present(&r->samples[n].metrics, LP_M_DISK_MAX);
	columns = v3 ? LP_M_COUNT : LP_M_DISK_MAX;
	start = r->samples[0].end_ms - r->samples[0].duration_ms;
	ok = append(buf, cap, &pos,
		    "{\"schema_version\":%d,\"boot_id\":\"%s\",\"sequence\":%lld,\"config_version\":%lld,\"trigger\":\"%s\","
		    "\"agent\":{\"name\":\"" LP_AGENT_NAME "\",\"version\":\"" LP_VERSION "\",\"os\":\"%s\",\"arch\":\"%s\"},"
		    "\"start_ms\":%lld,\"samples\":[",
		    v3 ? 3 : 2, r->boot_id, (long long)r->sequence, (long long)r->config_version, r->trigger, lp_os_name(), r->arch,
		    (long long)start);
	for (size_t n = 0; ok && n < r->count; n++) {
		const struct lp_sample *smp = &r->samples[n];
		if (smp->duration_ms < 1000 || smp->duration_ms > 3600000 || smp->end_ms - start < smp->duration_ms)
			return -1;
		ok = append(buf, cap, &pos, "%s[%lld,%lld", n ? "," : "", (long long)(smp->end_ms - start), (long long)smp->duration_ms);
		for (int i = 0; ok && i < columns; i++) {
			if (!lp_metric_present(&smp->metrics, i))
				ok = append(buf, cap, &pos, ",null");
			else if (lp_metric_is_percent(i))
				ok = append(buf, cap, &pos, ",%.2f", smp->metrics.value[i]);
			else
				ok = append(buf, cap, &pos, ",%.0f", smp->metrics.value[i]);
		}
		ok = ok && append(buf, cap, &pos, "]");
	}
	ok = ok && append(buf, cap, &pos, "]");
	/* A path the server would refuse is left out: the alert then says only "Disk". */
	if (ok && v3 && r->disk_max_path && r->disk_max_path[0] && lp_clean_text(r->disk_max_path, 128)) {
		ok = append(buf, cap, &pos, ",\"disk_max_path\":");
		ok = ok && lp_json_string(buf, cap, &pos, r->disk_max_path);
	}
	ok = ok && append(buf, cap, &pos, "}");
	if (!ok || pos > LP_MAX_REPORT_BYTES)
		return -1;
	*len = pos;
	return 0;
}
