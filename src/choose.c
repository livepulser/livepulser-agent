#include "choose.h"

#include <stdio.h>
#include <string.h>

#include "agent.h"
#include "collector.h"
#include "picker.h"
#include "sources.h"

static void percent(uint64_t used, uint64_t total, char *out, size_t cap)
{
	out[0] = '\0';
	if (total > 0)
		snprintf(out, cap, "%.0f%% used", 100.0 * (double)used / (double)total);
}

static const char *kind_name(const struct lp_adapter *a)
{
	switch (a->kind) {
	case LP_ADAPTER_ETHERNET: return "Ethernet";
	case LP_ADAPTER_WIFI: return "Wi-Fi";
	default: return "Virtual";
	}
}

static struct lp_pick_item *add(struct lp_pick_group *g)
{
	struct lp_pick_item *it;

	if (g->count >= LP_PICK_ITEMS)
		return NULL;
	it = &g->items[g->count++];
	memset(it, 0, sizeof *it);
	return it;
}

static void disk_group(struct lp_pick_group *g, const struct lp_disk *d, int n, const char *current)
{
	uint64_t total = 0, used = 0;
	int local = 0, root = -1;
	struct lp_pick_item *it;

	snprintf(g->title, sizeof g->title, "Disk");
	snprintf(g->hint, sizeof g->hint, "Overall still alerts when any one disk passes its limit");
	for (int i = 0; i < n; i++) {
		if (!lp_disk_in_overall(&d[i]))
			continue;
		local++;
		total += d[i].total;
		used += d[i].used;
	}
	if (local > 0 && (it = add(g))) {
		snprintf(it->name, sizeof it->name, "Overall");
		if (local == 1)
			snprintf(it->detail, sizeof it->detail, "Your one local disk");
		else
			snprintf(it->detail, sizeof it->detail, "All %d local disks as one", local);
		lp_format_bytes(total, it->size, sizeof it->size);
		percent(used, total, it->use, sizeof it->use);
		snprintf(it->value, sizeof it->value, "overall");
	}
	for (int i = 0; i < n; i++) {
		if (!(it = add(g)))
			break;
		snprintf(it->name, sizeof it->name, "%.*s", (int)sizeof it->name - 1, d[i].name);
		snprintf(it->detail, sizeof it->detail, "%s%s%s%s", d[i].fstype, d[i].label[0] ? ", " : "", d[i].label,
			 d[i].external ? (lp_disk_in_overall(&d[i]) ? ", USB" : ", USB, not in Overall") : "");
		lp_format_bytes(d[i].total, it->size, sizeof it->size);
		percent(d[i].used, d[i].total, it->use, sizeof it->use);
		memcpy(it->value, d[i].path, sizeof it->value);
		if (strcmp(d[i].path, "/") == 0)
			root = g->count - 1;
	}
	/* Today's default is "/" (the system drive on Windows). */
	g->selected = root >= 0 ? root : 0;
	for (int i = 0; current && *current && i < g->count; i++) {
		if (strcmp(g->items[i].value, current) == 0)
			g->selected = i;
	}
}

static void network_group(struct lp_pick_group *g, const struct lp_adapter *a, int n, const char *current)
{
	char route[LP_IFNAME_SIZE] = "";
	struct lp_pick_item *it;
	int physical = 0, connected = 0;

	snprintf(g->title, sizeof g->title, "Network");
	snprintf(g->hint, sizeof g->hint, "Overall counts physical adapters only");
	if (lp_os_default_interface(route) != LP_ROUTE_FOUND)
		route[0] = '\0';
	if ((it = add(g))) {
		snprintf(it->name, sizeof it->name, "Automatic");
		if (route[0])
			snprintf(it->detail, sizeof it->detail, "Follows the default route, now %s", route);
		else
			snprintf(it->detail, sizeof it->detail, "Follows the default route (none found now)");
		snprintf(it->value, sizeof it->value, "auto");
	}
	for (int i = 0; i < n; i++) {
		physical += a[i].physical;
		connected += a[i].physical && a[i].up;
	}
	if (physical > 0 && (it = add(g))) {
		snprintf(it->name, sizeof it->name, "Overall");
		if (physical == 1)
			snprintf(it->detail, sizeof it->detail, "Your one physical adapter");
		else
			snprintf(it->detail, sizeof it->detail, "All %d physical adapters as one", physical);
		snprintf(it->use, sizeof it->use, "%d connected", connected);
		snprintf(it->value, sizeof it->value, "overall");
	}
	for (int i = 0; i < n; i++) {
		bool same = strcmp(a[i].label, kind_name(&a[i])) == 0;
		if (lp_adapter_name_reserved(a[i].name))
			continue; /* would read as Automatic or Overall; it still counts in Overall */
		if (!(it = add(g)))
			break;
		snprintf(it->name, sizeof it->name, "%.*s", (int)sizeof it->name - 1, a[i].name);
		snprintf(it->detail, sizeof it->detail, "%s%s%s", kind_name(&a[i]), a[i].label[0] && !same ? ", " : "",
			 same ? "" : a[i].label);
		snprintf(it->use, sizeof it->use, "%s", a[i].up ? "connected" : "not connected");
		memcpy(it->value, a[i].name, sizeof a[i].name);
	}
	g->selected = 0;
	for (int i = 0; current && *current && i < g->count; i++) {
		if (strcmp(g->items[i].value, current) == 0)
			g->selected = i;
	}
}

static const struct lp_pick_item *chosen(const struct lp_pick_group *g)
{
	return &g->items[g->selected];
}

int lp_choose_main(const char *current_disk, const char *current_network, const char *choice_file)
{
	static struct lp_disk disks[LP_MAX_DISKS];
	static struct lp_adapter adapters[LP_MAX_ADAPTERS];
	static struct lp_picker p;
	const struct lp_pick_item *disk, *net;
	char err[160];
	int nd, na;

	nd = lp_os_disks(disks, LP_MAX_DISKS);
	na = lp_os_adapters(adapters, LP_MAX_ADAPTERS);
	if (nd < 0)
		nd = 0;
	if (na < 0)
		na = 0;
	memset(&p, 0, sizeof p);
	snprintf(p.title, sizeof p.title, "LivePulser agent %s", LP_VERSION);
	snprintf(p.subtitle, sizeof p.subtitle, "Choose what this server reports. You can change it later in the dashboard.");
	disk_group(&p.groups[0], disks, nd, current_disk);
	network_group(&p.groups[1], adapters, na, current_network);
	p.ngroups = 2;
	if (p.groups[0].count == 0) {
		fprintf(stderr, "%s: no disks found to choose from\n", LP_AGENT_NAME);
		return 1;
	}

	if (lp_pick_run(&p, err, sizeof err) != 0) {
		fprintf(stderr, "%s: cannot show the chooser: %s\n", LP_AGENT_NAME, err);
		return 1;
	}
	if (p.state == LP_PICK_INTERRUPTED)
		return 130;
	if (p.state != LP_PICK_DONE) {
		printf("Nothing changed.\n");
		return 2;
	}
	disk = chosen(&p.groups[0]);
	net = chosen(&p.groups[1]);
	printf("Disk: %s (%s)\nNetwork: %s (%s)\n", disk->name, disk->detail, net->name, net->detail);
	if (choice_file) {
		FILE *f = fopen(choice_file, "w");
		if (!f || fprintf(f, "disk=%s\nnetwork=%s\n", disk->value, net->value) < 0 || fclose(f) != 0) {
			fprintf(stderr, "%s: cannot write %s\n", LP_AGENT_NAME, choice_file);
			return 1;
		}
	}
	return 0;
}
