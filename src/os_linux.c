#include <dirent.h>
#include <limits.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "collector.h"
#include "procfs.h"
#include "sources.h"

static char proc_root[256] = "/proc";

static FILE *open_proc(const char *name)
{
	char path[320];

	snprintf(path, sizeof path, "%s/%s", proc_root, name);
	return fopen(path, "re");
}

int lp_os_init(void)
{
#ifdef LP_TESTING
	const char *root = getenv("LP_TEST_PROC_ROOT");
	if (root && *root)
		snprintf(proc_root, sizeof proc_root, "%s", root);
#endif
	return 0;
}

void lp_os_cleanup(void)
{
}

int lp_os_cpu(struct lp_cpu *out)
{
	FILE *f = open_proc("stat");
	int rc;

	if (!f)
		return -1;
	rc = lp_parse_stat(f, out);
	fclose(f);
	return rc;
}

static int read_meminfo(struct lp_meminfo *m)
{
	FILE *f = open_proc("meminfo");
	int rc;

	if (!f)
		return -1;
	rc = lp_parse_meminfo(f, m);
	fclose(f);
	return rc;
}

int lp_os_memory(double *out)
{
	struct lp_meminfo m;

	return read_meminfo(&m) == 0 ? lp_memory_percent(&m, out) : -1;
}

int lp_os_swap(double *out)
{
	struct lp_meminfo m;

	return read_meminfo(&m) == 0 ? lp_swap_percent(&m, out) : -1;
}

int lp_os_disk(const char *path, double *out)
{
	struct statvfs vfs;

	if (statvfs(path, &vfs) != 0)
		return -1;
	return lp_used_percent((uint64_t)vfs.f_blocks, (uint64_t)vfs.f_bfree, out);
}

int lp_os_net(const char *ifname, uint64_t *id, uint64_t *rx, uint64_t *tx)
{
	FILE *f;
	int rc;

	*id = if_nametoindex(ifname);
	if (*id == 0 || !(f = open_proc("net/dev")))
		return -1;
	rc = lp_parse_netdev(f, ifname, rx, tx);
	fclose(f);
	return rc;
}

enum lp_route_result lp_os_default_interface(char name[LP_IFNAME_SIZE])
{
	enum lp_route_result r = LP_ROUTE_NONE;
	FILE *f;

	if ((f = open_proc("net/route"))) {
		r = lp_route_v4(f, name);
		fclose(f);
	}
	if (r == LP_ROUTE_NONE && (f = open_proc("net/ipv6_route"))) {
		r = lp_route_v6(f, name);
		fclose(f);
	}
	return r;
}

static bool read_sys(const char *path, char *buf, size_t cap)
{
	FILE *f = fopen(path, "re");
	bool ok;

	if (!f)
		return false;
	ok = fgets(buf, (int)cap, f) != NULL;
	fclose(f);
	if (ok)
		buf[strcspn(buf, "\n")] = '\0';
	return ok;
}

static bool sys_exists(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0;
}

enum device_class { DEVICE_LOCAL, DEVICE_EXTERNAL, DEVICE_SKIP };

/* Loop, RAM and network block devices are skipped; USB and removable disks are external. */
static enum device_class classify(const struct lp_mount *m)
{
	unsigned major = m->major, minor = m->minor;
	char link[96], real[PATH_MAX], buf[16];
	const char *name;
	struct stat st;

	/* The source's numbers are the real device for btrfs, whose mounts get anonymous ones.
	 * Inside the systemd service /dev is private, so this falls back to the mount's numbers. */
	if (m->source[0] == '/' && stat(m->source, &st) == 0 && S_ISBLK(st.st_mode)) {
		major = major(st.st_rdev);
		minor = minor(st.st_rdev);
	} else if (strncmp(m->source, "/dev/", 5) == 0 && !strchr(m->source + 5, '/')) {
		/* The service's private /dev hides the disk; /sys still names its numbers. */
		unsigned a, b;
		snprintf(link, sizeof link, "/sys/class/block/%.64s/dev", m->source + 5);
		if (read_sys(link, buf, sizeof buf) && sscanf(buf, "%u:%u", &a, &b) == 2) {
			major = a;
			minor = b;
		}
	}
	if (major == 0)
		return DEVICE_LOCAL; /* no block device of its own: zfs, or btrfs on device mapper */
	snprintf(link, sizeof link, "/sys/dev/block/%u:%u", major, minor);
	if (!realpath(link, real))
		return DEVICE_LOCAL;
	name = strrchr(real, '/');
	name = name ? name + 1 : real;
#ifdef LP_TESTING
	if (getenv("LP_TEST_ALLOW_LOOP") && strncmp(name, "loop", 4) == 0)
		return DEVICE_LOCAL;
#endif
	if (strncmp(name, "loop", 4) == 0 || strncmp(name, "ram", 3) == 0 || strncmp(name, "zram", 4) == 0 ||
	    strncmp(name, "nbd", 3) == 0 || strncmp(name, "rbd", 3) == 0)
		return DEVICE_SKIP;
	if (strstr(real, "/usb"))
		return DEVICE_EXTERNAL;
	/* A partition's removable flag sits on its disk. */
	snprintf(link, sizeof link, "/sys/dev/block/%u:%u/partition", major, minor);
	if (sys_exists(link))
		snprintf(link, sizeof link, "/sys/dev/block/%u:%u/../removable", major, minor);
	else
		snprintf(link, sizeof link, "/sys/dev/block/%u:%u/removable", major, minor);
	return read_sys(link, buf, sizeof buf) && strcmp(buf, "1") == 0 ? DEVICE_EXTERNAL : DEVICE_LOCAL;
}

int lp_os_disks(struct lp_disk *out, int cap)
{
	static struct lp_mount mounts[LP_MAX_MOUNTS];
	static struct lp_mount_space space[LP_MAX_MOUNTS];
	FILE *f = open_proc("self/mountinfo");
	int n;

	if (!f)
		return -1;
	n = lp_parse_mountinfo(f, mounts, LP_MAX_MOUNTS);
	fclose(f);
	if (n < 0)
		return -1;
	for (int i = 0; i < n; i++) {
		const struct lp_mount *m = &mounts[i];
		struct statvfs vfs;
		enum device_class cls;
		char key[80];

		memset(&space[i], 0, sizeof space[i]);
		if (m->readonly || !lp_mount_space_key(m, key, sizeof key) || (cls = classify(m)) == DEVICE_SKIP)
			continue;
		if (statvfs(m->path, &vfs) != 0 || vfs.f_blocks == 0 || vfs.f_bfree > vfs.f_blocks)
			continue;
		space[i].measured = true;
		space[i].external = cls == DEVICE_EXTERNAL;
		space[i].total = (uint64_t)vfs.f_blocks * vfs.f_frsize;
		space[i].used = (uint64_t)(vfs.f_blocks - vfs.f_bfree) * vfs.f_frsize;
	}
	return lp_merge_mounts(mounts, space, n, out, cap);
}

int lp_os_adapters(struct lp_adapter *out, int cap)
{
	char route[LP_IFNAME_SIZE] = "", path[128], buf[32];
	DIR *d = opendir("/sys/class/net");
	struct dirent *e;
	int count = 0;

	if (!d)
		return -1;
	if (lp_os_default_interface(route) != LP_ROUTE_FOUND)
		route[0] = '\0';
	while (count < cap && (e = readdir(d))) {
		struct lp_adapter a;
		bool ether;

		if (e->d_name[0] == '.' || strcmp(e->d_name, "lo") == 0 || strlen(e->d_name) >= sizeof a.name)
			continue;
		memset(&a, 0, sizeof a);
		snprintf(a.name, sizeof a.name, "%.*s", (int)sizeof a.name - 1, e->d_name); /* fits: checked above */
		snprintf(path, sizeof path, "/sys/class/net/%s/type", a.name);
		ether = read_sys(path, buf, sizeof buf) && strcmp(buf, "1") == 0;
		snprintf(path, sizeof path, "/sys/class/net/%s/device", a.name);
		a.physical = ether && sys_exists(path);
		snprintf(path, sizeof path, "/sys/class/net/%s/wireless", a.name);
		a.kind = sys_exists(path) ? LP_ADAPTER_WIFI : ether ? LP_ADAPTER_ETHERNET : LP_ADAPTER_OTHER;
		snprintf(path, sizeof path, "/sys/class/net/%s/phy80211", a.name);
		if (sys_exists(path))
			a.kind = LP_ADAPTER_WIFI;
		snprintf(path, sizeof path, "/sys/class/net/%s/operstate", a.name);
		a.up = read_sys(path, buf, sizeof buf) && strcmp(buf, "up") == 0;
		/* Virtual adapters are listed only when the default route uses one (a bridge, a bond). */
		if (!a.physical && strcmp(a.name, route) != 0)
			continue;
		out[count++] = a;
	}
	closedir(d);
	lp_sort_adapters(out, count);
	return count;
}
