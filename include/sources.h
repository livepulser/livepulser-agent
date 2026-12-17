#ifndef LP_SOURCES_H
#define LP_SOURCES_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "agent.h"

#define LP_MAX_DISKS 32
#define LP_MAX_ADAPTERS 32
#define LP_MAX_MOUNTS 512

/*
 * One disk as the agent can measure it. Mounts that share the same space (bind
 * mounts, btrfs subvolumes, the APFS volumes of one container, the ZFS datasets
 * of one pool) are merged into one disk, so a total never counts the same space
 * twice. Temporary, virtual, network and read-only filesystems are left out.
 * USB and removable disks are listed, so one can be watched on its own, but they
 * are not part of the overall total.
 */
struct lp_disk {
	char path[LP_DISK_PATH_SIZE]; /* the value measured for a single disk */
	char name[LP_DISK_PATH_SIZE]; /* how to show it: the path, or "C:" on Windows */
	char fstype[16];
	char label[48]; /* volume name where the system has one */
	bool external;  /* USB or removable */
	uint64_t total; /* bytes */
	uint64_t used;  /* bytes */
};

enum lp_adapter_kind {
	LP_ADAPTER_ETHERNET,
	LP_ADAPTER_WIFI,
	LP_ADAPTER_OTHER,
};

/*
 * A network adapter. Only physical adapters (Ethernet, Wi-Fi) count towards an
 * overall total: loopback, container, VM and VPN adapters carry the same traffic
 * a second time.
 */
struct lp_adapter {
	char name[LP_IFNAME_SIZE];
	char label[64]; /* the system's description, where it has one */
	enum lp_adapter_kind kind;
	bool physical;
	bool up;
};

/* Implemented once per operating system; each returns the number found, or -1. */
int lp_os_disks(struct lp_disk *out, int cap);
int lp_os_adapters(struct lp_adapter *out, int cap);

/* Linux /proc/self/mountinfo, kept apart from the OS code so it can be tested. */
struct lp_mount {
	unsigned major;
	unsigned minor;
	bool readonly;
	bool bind; /* mounts a subdirectory of the filesystem, not its root */
	char path[LP_DISK_PATH_SIZE];
	char fstype[16];
	char source[128];
};

/* Reads the mounts of local disk filesystems; returns the number read, or -1. */
int lp_parse_mountinfo(FILE *f, struct lp_mount *out, int cap);
/* True for filesystem types that live on a local disk. */
bool lp_local_fstype(const char *fstype);
/* Mounts with the same key share their space. Returns false when the mount has no key. */
bool lp_mount_space_key(const struct lp_mount *m, char *key, size_t cap);

/* What the system says about one mount: whether it counts, and its size. */
struct lp_mount_space {
	bool measured; /* false: left out (read-only, a loop device, statvfs failed) */
	bool external;
	uint64_t total;
	uint64_t used;
};
/*
 * Merges mounts into disks, one per space key, so shared space counts once. Each ZFS
 * dataset's data counts once per pool, however many times it is mounted. Returns the
 * number of disks.
 */
int lp_merge_mounts(const struct lp_mount *m, const struct lp_mount_space *space, int n, struct lp_disk *out, int cap);

/*
 * Overall counts local disks. The system disk ("/", or the system drive on Windows)
 * always counts, even when it is attached by USB (a Raspberry Pi booting from a USB
 * SSD), so Overall never leaves out the disk the system runs from.
 */
bool lp_disk_in_overall(const struct lp_disk *d);
/*
 * All disks in Overall as one: the used share of their combined space, and the
 * fullest single disk (its index in max_index). Returns -1 when none counts.
 */
int lp_disks_overall(const struct lp_disk *d, int n, double *percent, double *max_percent, int *max_index);

/* The inventory upload is kept well under the receiver's 8 KiB body limit. */
#define LP_INVENTORY_MAX_BYTES 7680
/*
 * Writes the inventory JSON (PUT /v1/resource/<id>/inventory). Entries the server
 * would refuse (control characters, invalid UTF-8, too long, an adapter named
 * "overall") are left out, and entries stop when the body would grow too large.
 */
int lp_inventory_write(const struct lp_disk *d, int nd, const struct lp_adapter *a, int na, const char *default_if,
		       char *buf, size_t cap, size_t *len);

/* "overall" and "auto" are choices of their own: an adapter with such a name can't be chosen. */
bool lp_adapter_name_reserved(const char *name);

/* Orders adapters by name. */
void lp_sort_adapters(struct lp_adapter *a, int n);

/* "98 GB", "1.2 TB": binary units, as most system tools show them. */
void lp_format_bytes(uint64_t bytes, char *out, size_t cap);

#endif
