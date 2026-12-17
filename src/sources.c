#include "sources.h"

#include "protocol.h"

#include <stdlib.h>
#include <string.h>

/* Filesystems that live on a local disk. tmpfs, overlay, squashfs (snaps), network
 * and FUSE filesystems other than fuseblk (NTFS-3G on a block device) stay out. */
static const char *const local_fstypes[] = {
	"ext2", "ext3", "ext4", "xfs", "btrfs", "zfs", "f2fs", "jfs", "reiserfs", "bcachefs",
	"vfat", "exfat", "ntfs", "ntfs3", "fuseblk", "apfs", "hfs", "msdos", "ufs",
};

bool lp_local_fstype(const char *fstype)
{
	for (size_t i = 0; i < sizeof local_fstypes / sizeof local_fstypes[0]; i++) {
		if (strcmp(fstype, local_fstypes[i]) == 0)
			return true;
	}
	return false;
}

/* mountinfo escapes space, tab, newline and backslash as \ooo. */
static void unescape(const char *in, char *out, size_t cap)
{
	size_t n = 0;

	while (*in && n + 1 < cap) {
		if (in[0] == '\\' && in[1] >= '0' && in[1] <= '3' && in[2] >= '0' && in[2] <= '7' && in[3] >= '0' &&
		    in[3] <= '7') {
			out[n++] = (char)((in[1] - '0') * 64 + (in[2] - '0') * 8 + (in[3] - '0'));
			in += 4;
		} else {
			out[n++] = *in++;
		}
	}
	out[n] = '\0';
}

static bool has_option(const char *options, const char *want)
{
	size_t n = strlen(want);

	for (const char *p = options; *p;) {
		const char *end = strchr(p, ',');
		size_t len = end ? (size_t)(end - p) : strlen(p);
		if (len == n && strncmp(p, want, n) == 0)
			return true;
		if (!end)
			break;
		p = end + 1;
	}
	return false;
}

static bool has_control(const char *s)
{
	for (; *s; s++) {
		if ((unsigned char)*s < 0x20 || *s == 0x7f)
			return true;
	}
	return false;
}

/*
 * 36 35 98:0 /mnt1 /mnt/parent rw,noatime master:1 - ext3 /dev/root rw,errors=continue
 * ID, parent, major:minor, root, mount point, options, optional fields, "-", type, source, super options.
 */
int lp_parse_mountinfo(FILE *f, struct lp_mount *out, int cap)
{
	char line[4096];
	int count = 0;

	while (count < cap && fgets(line, sizeof line, f)) {
		char *field[16], *p = line;
		int n = 0, dash = -1;
		struct lp_mount m;

		if (!strchr(line, '\n') && !feof(f)) {
			int c;
			while ((c = fgetc(f)) != EOF && c != '\n')
				;
			continue;
		}
		line[strcspn(line, "\n")] = '\0';
		while (*p && n < 16) {
			while (*p == ' ')
				p++;
			if (!*p)
				break;
			field[n] = p;
			p += strcspn(p, " ");
			if (*p)
				*p++ = '\0';
			if (dash < 0 && strcmp(field[n], "-") == 0)
				dash = n;
			n++;
		}
		/* After "-": type, source and the superblock options, all three needed. */
		if (dash < 6 || n < dash + 4)
			continue;
		memset(&m, 0, sizeof m);
		if (sscanf(field[2], "%u:%u", &m.major, &m.minor) != 2)
			continue;
		if (strlen(field[dash + 1]) >= sizeof m.fstype || !lp_local_fstype(field[dash + 1]))
			continue;
		snprintf(m.fstype, sizeof m.fstype, "%s", field[dash + 1]);
		unescape(field[4], m.path, sizeof m.path);
		unescape(field[dash + 2], m.source, sizeof m.source);
		/* The superblock options, not the mount's: systemd's ProtectSystem= remounts every
		 * mount read-only inside the service, which says nothing about the disk. */
		m.readonly = has_option(field[dash + 3], "ro");
		m.bind = strcmp(field[3], "/") != 0 && strcmp(m.fstype, "btrfs") != 0;
		if (m.path[0] != '/' || has_control(m.path))
			continue;
		out[count++] = m;
	}
	return count;
}

bool lp_mount_space_key(const struct lp_mount *m, char *key, size_t cap)
{
	if (strcmp(m->fstype, "zfs") == 0) {
		/* Every dataset of a pool shares the pool's free space. */
		size_t n = strcspn(m->source, "/");
		if (n == 0)
			return false;
		snprintf(key, cap, "zfs:%.*s", (int)n, m->source);
		return true;
	}
	if (strcmp(m->fstype, "btrfs") == 0 && m->source[0] == '/') {
		/* Subvolumes get their own device numbers but share the device's space. */
		snprintf(key, cap, "btrfs:%s", m->source);
		return true;
	}
	snprintf(key, cap, "dev:%u:%u", m->major, m->minor);
	return true;
}

/* A dataset mounted twice holds its data once (PrivateTmp= binds /tmp from the root dataset). */
static bool zfs_dataset_counted(const struct lp_mount *m, const bool *counted, int i)
{
	for (int j = 0; j < i; j++)
		if (counted[j] && strcmp(m[j].fstype, "zfs") == 0 && strcmp(m[j].source, m[i].source) == 0)
			return true;
	return false;
}

int lp_merge_mounts(const struct lp_mount *m, const struct lp_mount_space *space, int n, struct lp_disk *out, int cap)
{
	static bool counted[LP_MAX_MOUNTS];
	char keys[LP_MAX_DISKS][80];
	bool bind[LP_MAX_DISKS];
	int count = 0;

	if (cap > LP_MAX_DISKS)
		cap = LP_MAX_DISKS;
	if (n > LP_MAX_MOUNTS)
		n = LP_MAX_MOUNTS;
	for (int i = 0; i < n; i++) {
		char key[80];
		int at;

		counted[i] = false;
		if (!space[i].measured || !lp_mount_space_key(&m[i], key, sizeof key))
			continue;
		for (at = 0; at < count && strcmp(keys[at], key) != 0; at++)
			;
		if (at == count) {
			if (count == cap)
				continue;
			memset(&out[at], 0, sizeof out[at]);
			snprintf(out[at].path, sizeof out[at].path, "%s", m[i].path);
			snprintf(out[at].fstype, sizeof out[at].fstype, "%s", m[i].fstype);
			out[at].external = space[i].external;
			out[at].total = space[i].total;
			out[at].used = space[i].used;
			snprintf(keys[at], sizeof keys[at], "%s", key);
			bind[at] = m[i].bind;
			counted[i] = true;
			count++;
			continue;
		}
		if (strcmp(m[i].fstype, "zfs") == 0 && !zfs_dataset_counted(m, counted, i)) {
			/* Datasets share the pool's free space but each holds its own data. */
			uint64_t free_a = out[at].total - out[at].used, free_b = space[i].total - space[i].used;
			out[at].used += space[i].used;
			out[at].total = out[at].used + (free_a > free_b ? free_a : free_b);
			counted[i] = true;
		}
		/* Show the mount people know: the whole filesystem, then the shortest path. */
		if ((bind[at] && !m[i].bind) || (bind[at] == m[i].bind && strlen(m[i].path) < strlen(out[at].path))) {
			snprintf(out[at].path, sizeof out[at].path, "%s", m[i].path);
			bind[at] = m[i].bind;
		}
	}
	for (int i = 0; i < count; i++)
		snprintf(out[i].name, sizeof out[i].name, "%s", out[i].path);
	return count;
}

void lp_format_bytes(uint64_t bytes, char *out, size_t cap)
{
	static const char *const units[] = {"B", "KB", "MB", "GB", "TB", "PB", "EB"};
	double v = (double)bytes;
	int u = 0;

	while (v >= 1024 && u < 6) {
		v /= 1024;
		u++;
	}
	if (u == 0)
		snprintf(out, cap, "%llu B", (unsigned long long)bytes);
	else if (v < 10)
		snprintf(out, cap, "%.1f %s", v, units[u]);
	else
		snprintf(out, cap, "%.0f %s", v, units[u]);
}

bool lp_adapter_name_reserved(const char *name)
{
	return strcmp(name, "overall") == 0 || strcmp(name, "auto") == 0;
}

void lp_sort_adapters(struct lp_adapter *a, int n)
{
	for (int i = 1; i < n; i++) {
		struct lp_adapter t = a[i];
		int j = i;
		while (j > 0 && strcmp(a[j - 1].name, t.name) > 0) {
			a[j] = a[j - 1];
			j--;
		}
		a[j] = t;
	}
}

bool lp_disk_in_overall(const struct lp_disk *d)
{
	return !d->external || strcmp(d->path, "/") == 0;
}

int lp_disks_overall(const struct lp_disk *d, int n, double *percent, double *max_percent, int *max_index)
{
	uint64_t total = 0, used = 0;
	double best = -1;
	int at = -1;

	for (int i = 0; i < n; i++) {
		double p;
		if (!lp_disk_in_overall(&d[i]) || d[i].total == 0 || d[i].used > d[i].total)
			continue;
		total += d[i].total;
		used += d[i].used;
		p = 100.0 * (double)d[i].used / (double)d[i].total;
		if (p > best) {
			best = p;
			at = i;
		}
	}
	if (at < 0)
		return -1;
	*percent = 100.0 * (double)used / (double)total;
	*max_percent = best;
	*max_index = at;
	return 0;
}

static bool put(char *buf, size_t cap, size_t *pos, const char *s)
{
	size_t n = strlen(s);

	if (*pos >= cap || n >= cap - *pos)
		return false;
	memcpy(buf + *pos, s, n + 1);
	*pos += n;
	return true;
}

static const char *const adapter_kinds[] = {"ethernet", "wifi", "other"};

int lp_inventory_write(const struct lp_disk *d, int nd, const struct lp_adapter *a, int na, const char *default_if,
		       char *buf, size_t cap, size_t *len)
{
	/* Room kept for the closing of the lists and the object; disks get at most two
	 * thirds, so the adapters always fit (many container mounts, a long disk list). */
	size_t limit = cap < LP_INVENTORY_MAX_BYTES ? cap : LP_INVENTORY_MAX_BYTES, pos = 0, inner = limit - 32;
	size_t disk_inner = inner * 2 / 3;
	char num[64];
	int written = 0;

	if (limit < 256)
		return -1;
	if (!put(buf, inner, &pos, "{\"schema_version\":1,\"default_interface\":") ||
	    !lp_json_string(buf, inner, &pos, lp_clean_text(default_if, 64) ? default_if : "") ||
	    !put(buf, inner, &pos, ",\"disks\":["))
		return -1;
	for (int i = 0; i < nd && written < 32; i++) {
		size_t mark = pos;
		bool ok;
		if (!lp_clean_text(d[i].path, 256) || !lp_clean_text(d[i].name, 256) || !lp_clean_text(d[i].fstype, 32) ||
		    !lp_clean_text(d[i].label, 64) || !d[i].path[0])
			continue;
		snprintf(num, sizeof num, ",\"total\":%llu,\"external\":%s,\"overall\":%s}", (unsigned long long)d[i].total,
			 d[i].external ? "true" : "false", lp_disk_in_overall(&d[i]) ? "true" : "false");
		ok = put(buf, disk_inner, &pos, written ? ",{\"path\":" : "{\"path\":") &&
		     lp_json_string(buf, disk_inner, &pos, d[i].path) && put(buf, disk_inner, &pos, ",\"name\":") &&
		     lp_json_string(buf, disk_inner, &pos, d[i].name) && put(buf, disk_inner, &pos, ",\"fs\":") &&
		     lp_json_string(buf, disk_inner, &pos, d[i].fstype) && put(buf, disk_inner, &pos, ",\"label\":") &&
		     lp_json_string(buf, disk_inner, &pos, d[i].label) && put(buf, disk_inner, &pos, num);
		if (!ok) {
			pos = mark;
			buf[pos] = '\0';
			break;
		}
		written++;
	}
	if (!put(buf, inner, &pos, "],\"adapters\":["))
		return -1;
	written = 0;
	for (int i = 0; i < na && written < 32; i++) {
		size_t mark = pos;
		bool ok;
		if (!a[i].name[0] || !lp_clean_text(a[i].name, 64) || !lp_clean_text(a[i].label, 128) ||
		    lp_adapter_name_reserved(a[i].name) || a[i].kind < LP_ADAPTER_ETHERNET || a[i].kind > LP_ADAPTER_OTHER)
			continue;
		snprintf(num, sizeof num, ",\"kind\":\"%s\",\"physical\":%s,\"up\":%s}", adapter_kinds[a[i].kind],
			 a[i].physical ? "true" : "false", a[i].up ? "true" : "false");
		ok = put(buf, inner, &pos, written ? ",{\"name\":" : "{\"name\":") && lp_json_string(buf, inner, &pos, a[i].name) &&
		     put(buf, inner, &pos, ",\"label\":") && lp_json_string(buf, inner, &pos, a[i].label) && put(buf, inner, &pos, num);
		if (!ok) {
			pos = mark;
			buf[pos] = '\0';
			break;
		}
		written++;
	}
	if (!put(buf, limit, &pos, "]}"))
		return -1;
	*len = pos;
	return 0;
}
