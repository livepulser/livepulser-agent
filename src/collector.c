#include "collector.h"

#include <stdio.h>
#include <string.h>

#include "log.h"
#include "platform.h"

#define ROUTE_UNSET (-1)
#define ROUTE_INVALID_NAME (-2)

int lp_collector_init(struct lp_collector *c)
{
	memset(c, 0, sizeof *c);
	c->route_status = ROUTE_UNSET;
	return lp_os_init();
}

void lp_collector_cleanup(void)
{
	lp_os_cleanup();
}

/* Network "overall": every physical adapter, the same set the installer showed. */
static bool select_overall(struct lp_collector *c)
{
	struct lp_adapter list[LP_MAX_ADAPTERS];
	char member[LP_MAX_ADAPTERS][LP_IFNAME_SIZE];
	char names[160] = "";
	int n = lp_os_adapters(list, LP_MAX_ADAPTERS), k = 0, status;

	memset(member, 0, sizeof member);
	for (int i = 0; i < n; i++) {
		if (list[i].physical)
			memcpy(member[k++], list[i].name, LP_IFNAME_SIZE);
	}
	status = k ? LP_ROUTE_FOUND : LP_ROUTE_NONE;
	if (c->overall && status == c->route_status && k == c->members && memcmp(member, c->member, sizeof member) == 0)
		return false;
	c->overall = true;
	c->route_status = status;
	c->members = k;
	memcpy(c->member, member, sizeof member);
	snprintf(c->ifname, sizeof c->ifname, "%s", LP_OVERALL);
	for (int i = 0, at = 0; i < k; i++) {
		size_t sep = i ? 2 : 0, len = strlen(member[i]);
		if (at + sep + len >= sizeof names)
			break; /* the log line only; every member is still measured */
		memcpy(names + at, ", ", sep);
		memcpy(names + at + sep, member[i], len + 1);
		at += (int)(sep + len);
	}
	if (k)
		lp_log(LP_INFO, "measuring %d physical network adapter%s as one: %s", k, k == 1 ? "" : "s", names);
	else
		lp_log(LP_WARN, "no physical network adapter found; network usage is unavailable");
	return true;
}

bool lp_collector_select(struct lp_collector *c, const struct lp_config *cfg, int64_t now_ms, bool force)
{
	char name[LP_IFNAME_SIZE] = "";
	int status;

	if (!force && c->route_status != ROUTE_UNSET && now_ms - c->route_checked_ms < lp_seconds(300))
		return false;
	c->route_checked_ms = now_ms;
	if (cfg->net_overall)
		return select_overall(c);
	if (c->overall) {
		/* Leaving Overall: the next comparison must see a change. */
		c->overall = false;
		c->members = 0;
		c->route_status = ROUTE_UNSET;
	}
	if (cfg->interface_explicit) {
		status = cfg->interface_valid ? LP_ROUTE_FOUND : ROUTE_INVALID_NAME;
		if (cfg->interface_valid)
			snprintf(name, sizeof name, "%s", cfg->ifname);
	} else {
		status = lp_os_default_interface(name);
	}
	if (status == c->route_status && strcmp(name, c->ifname) == 0)
		return false;

	c->route_status = status;
	snprintf(c->ifname, sizeof c->ifname, "%s", name);
	switch (status) {
	case LP_ROUTE_FOUND:
		lp_log(LP_INFO, "measuring network interface %s%s", name, cfg->interface_explicit ? "" : " (default route)");
		break;
	case LP_ROUTE_AMBIGUOUS:
		lp_log(LP_WARN, "several default routes have equal priority; set network_interface in the dashboard to report network usage");
		break;
	case ROUTE_INVALID_NAME:
		lp_log(LP_WARN, "configured network interface name is not valid on this system; network usage is unavailable");
		break;
	default:
		lp_log(LP_WARN, "no default route found; set network_interface in the dashboard to report network usage");
		break;
	}
	return true;
}

void lp_collect_counters(const struct lp_collector *c, struct lp_counters *out)
{
	memset(out, 0, sizeof *out);
	lp_clock_now(&out->clock);
	if (lp_os_cpu(&out->cpu) != 0)
		out->cpu.valid = false;
	if (c->route_status != LP_ROUTE_FOUND)
		return;
	snprintf(out->ifname, sizeof out->ifname, "%s", c->ifname);
	if (c->overall) {
		/*
		 * The id covers every member and its interface id, so a window where an
		 * adapter came, went or was recreated (counters reset) gives no rate.
		 */
		uint64_t h = 1469598103934665603ULL;
		for (int i = 0; i < c->members; i++) {
			uint64_t id = 0, rx = 0, tx = 0;
			if (lp_os_net(c->member[i], &id, &rx, &tx) == 0) {
				out->rx += rx;
				out->tx += tx;
				out->net_valid = true;
			} else {
				id = 0;
			}
			for (const char *p = c->member[i]; *p; p++)
				h = (h ^ (unsigned char)*p) * 1099511628211ULL;
			h = (h ^ id) * 1099511628211ULL;
		}
		out->if_id = h;
		return;
	}
	out->net_valid = lp_os_net(c->ifname, &out->if_id, &out->rx, &out->tx) == 0;
}

/* Disk "overall": every local disk as one, plus the fullest one for the alert. */
static void overall_disk(struct lp_metrics *m, char *path, size_t cap)
{
	static struct lp_disk disks[LP_MAX_DISKS];
	int n = lp_os_disks(disks, LP_MAX_DISKS), at = -1;

	if (n > 0 && lp_disks_overall(disks, n, &m->value[LP_M_DISK], &m->value[LP_M_DISK_MAX], &at) == 0) {
		m->ok[LP_M_DISK] = m->ok[LP_M_DISK_MAX] = true;
		if (path)
			snprintf(path, cap, "%s", disks[at].name);
	}
}

void lp_collect_metrics(const struct lp_config *cfg, const struct lp_counters *start, const struct lp_counters *end,
			int64_t duration_ms, struct lp_metrics *m, char *disk_max_path, size_t cap)
{
	memset(m, 0, sizeof *m);
	if (disk_max_path && cap)
		disk_max_path[0] = '\0';
	m->ok[LP_M_CPU] = lp_cpu_percent(&start->cpu, &end->cpu, &m->value[LP_M_CPU]) == 0;
	m->ok[LP_M_MEMORY] = lp_os_memory(&m->value[LP_M_MEMORY]) == 0;
	m->ok[LP_M_SWAP] = lp_os_swap(&m->value[LP_M_SWAP]) == 0;
	if (cfg->disk_overall)
		overall_disk(m, disk_max_path, cap);
	else
		m->ok[LP_M_DISK] = cfg->disk_path_valid && lp_os_disk(cfg->disk_path, &m->value[LP_M_DISK]) == 0;
	if (start->net_valid && end->net_valid && start->if_id == end->if_id && strcmp(start->ifname, end->ifname) == 0) {
		m->ok[LP_M_NET_TX] = lp_rate(start->tx, end->tx, duration_ms, &m->value[LP_M_NET_TX]) == 0;
		m->ok[LP_M_NET_RX] = lp_rate(start->rx, end->rx, duration_ms, &m->value[LP_M_NET_RX]) == 0;
	}
}
