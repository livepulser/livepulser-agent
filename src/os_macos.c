#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <mach/mach.h>
#include <stdio.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_media.h>
#include <net/route.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "collector.h"
#include "platform.h"
#include "sources.h"



static mach_port_t host;

int lp_os_init(void)
{
	host = mach_host_self();
	return 0;
}

void lp_os_cleanup(void)
{
	mach_port_deallocate(mach_task_self(), host);
}

/* Per-CPU tick counters are 32-bit; a wrap shows up as a decrease and invalidates that window. */
int lp_os_cpu(struct lp_cpu *out)
{
	processor_info_array_t info;
	mach_msg_type_number_t count;
	natural_t ncpu;

	memset(out, 0, sizeof *out);
	if (host_processor_info(host, PROCESSOR_CPU_LOAD_INFO, &ncpu, &info, &count) != KERN_SUCCESS)
		return -1;
	for (natural_t i = 0; i < ncpu; i++) {
		const integer_t *t = info + (size_t)i * CPU_STATE_MAX;
		out->field[0] += (uint32_t)t[CPU_STATE_USER];
		out->field[1] += (uint32_t)t[CPU_STATE_NICE];
		out->field[2] += (uint32_t)t[CPU_STATE_SYSTEM];
		out->field[3] += (uint32_t)t[CPU_STATE_IDLE];
	}
	vm_deallocate(mach_task_self(), (vm_address_t)info, (vm_size_t)count * sizeof(integer_t));
	out->ncpu = (int)ncpu;
	out->idle = out->field[3];
	return lp_cpu_finish(out);
}

/* Matches Activity Monitor's "Memory Used": app memory + wired + compressed. */
int lp_os_memory(double *out)
{
	vm_statistics64_data_t vm;
	mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
	uint64_t total, used;
	size_t len = sizeof total;
	vm_size_t page;

	if (sysctlbyname("hw.memsize", &total, &len, NULL, 0) != 0 || host_page_size(host, &page) != KERN_SUCCESS ||
	    host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&vm, &count) != KERN_SUCCESS)
		return -1;
	if (vm.internal_page_count < vm.purgeable_count)
		return -1;
	used = ((uint64_t)vm.internal_page_count - vm.purgeable_count + vm.wire_count + vm.compressor_page_count) * page;
	if (used > total)
		return -1;
	return lp_used_percent(total, total - used, out);
}

/* macOS creates swap files on demand, so an empty swap area means 0% rather than unavailable. */
int lp_os_swap(double *out)
{
	struct xsw_usage sw;
	size_t len = sizeof sw;

	if (sysctlbyname("vm.swapusage", &sw, &len, NULL, 0) != 0)
		return -1;
	if (sw.xsu_total == 0) {
		*out = 0;
		return 0;
	}
	return lp_used_percent(sw.xsu_total, sw.xsu_avail, out);
}

int lp_os_disk(const char *path, double *out)
{
	struct statfs fs;

	if (statfs(path, &fs) != 0)
		return -1;
	return lp_used_percent(fs.f_blocks, fs.f_bfree, out);
}

int lp_os_net(const char *ifname, uint64_t *id, uint64_t *rx, uint64_t *tx)
{
	unsigned index = if_nametoindex(ifname);
	int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, (int)index};
	char buf[2048];
	size_t len = sizeof buf;

	if (index == 0 || sysctl(mib, 6, buf, &len, NULL, 0) != 0)
		return -1;
	for (size_t off = 0; off + sizeof(struct if_msghdr) <= len;) {
		const struct if_msghdr *ifm = (const struct if_msghdr *)(buf + off);
		if (ifm->ifm_msglen == 0 || off + ifm->ifm_msglen > len)
			break;
		if (ifm->ifm_type == RTM_IFINFO2 && ifm->ifm_index == index && ifm->ifm_msglen >= sizeof(struct if_msghdr2)) {
			const struct if_msghdr2 *m2 = (const struct if_msghdr2 *)ifm;
			*id = index;
			*rx = m2->ifm_data.ifi_ibytes;
			*tx = m2->ifm_data.ifi_obytes;
			return 0;
		}
		off += ifm->ifm_msglen;
	}
	return -1;
}

static bool zero_address(const struct sockaddr *sa)
{
	if (sa->sa_family == AF_INET)
		return ((const struct sockaddr_in *)(const void *)sa)->sin_addr.s_addr == 0;
	if (sa->sa_family == AF_INET6)
		return IN6_IS_ADDR_UNSPECIFIED(&((const struct sockaddr_in6 *)(const void *)sa)->sin6_addr);
	return false;
}

/*
 * The primary default route is the unscoped one; interface-scoped defaults (RTF_IFSCOPE)
 * exist for every additional network service and are not used for ordinary traffic.
 */
static enum lp_route_result default_route(int family, char name[LP_IFNAME_SIZE])
{
	int mib[6] = {CTL_NET, PF_ROUTE, 0, family, NET_RT_FLAGS, RTF_GATEWAY};
	unsigned found = 0;
	bool ambiguous = false;
	size_t len = 0;
	char *buf;

	if (sysctl(mib, 6, NULL, &len, NULL, 0) != 0 || len == 0 || len > 4 * 1024 * 1024)
		return LP_ROUTE_NONE;
	len += len / 8;
	if (!(buf = malloc(len)))
		return LP_ROUTE_NONE;
	if (sysctl(mib, 6, buf, &len, NULL, 0) != 0)
		len = 0;
	for (size_t off = 0; off + sizeof(struct rt_msghdr) <= len;) {
		const struct rt_msghdr *rtm = (const struct rt_msghdr *)(buf + off);
		const struct sockaddr *dst = (const struct sockaddr *)(rtm + 1);
		if (rtm->rtm_msglen == 0 || off + rtm->rtm_msglen > len)
			break;
		off += rtm->rtm_msglen;
		if (!(rtm->rtm_addrs & RTA_DST) || (rtm->rtm_flags & (RTF_HOST | RTF_IFSCOPE | RTF_REJECT)) ||
		    !(rtm->rtm_flags & RTF_UP) || (const char *)dst + sizeof(struct sockaddr) > (const char *)rtm + rtm->rtm_msglen)
			continue;
		if (dst->sa_family != family || !zero_address(dst) || rtm->rtm_index == 0)
			continue;
		if (found && found != rtm->rtm_index)
			ambiguous = true;
		found = rtm->rtm_index;
	}
	free(buf);
	if (!found)
		return LP_ROUTE_NONE;
	if (ambiguous)
		return LP_ROUTE_AMBIGUOUS;
	char ifname[IF_NAMESIZE];
	if (!if_indextoname(found, ifname) || strcmp(ifname, "lo0") == 0)
		return LP_ROUTE_NONE;
	snprintf(name, LP_IFNAME_SIZE, "%s", ifname);
	return LP_ROUTE_FOUND;
}

enum lp_route_result lp_os_default_interface(char name[LP_IFNAME_SIZE])
{
	enum lp_route_result r = default_route(AF_INET, name);

	return r == LP_ROUTE_NONE ? default_route(AF_INET6, name) : r;
}

static void cf_text(CFTypeRef v, char *out, size_t cap)
{
	out[0] = '\0';
	if (v && CFGetTypeID(v) == CFStringGetTypeID() &&
	    !CFStringGetCString((CFStringRef)v, out, (CFIndex)cap, kCFStringEncodingUTF8))
		out[0] = '\0';
}

static bool cf_true(CFDictionaryRef d, CFStringRef key)
{
	CFTypeRef v = CFDictionaryGetValue(d, key);

	return v && CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)v);
}

struct volume_info {
	bool known;
	bool external;
	bool image;
	char whole[32]; /* the disk, or the APFS container, whose space the volume shares */
	char label[48];
};

static void volume_info(DASessionRef session, const char *bsd, struct volume_info *info)
{
	DADiskRef disk, whole;
	CFDictionaryRef desc;

	memset(info, 0, sizeof *info);
	snprintf(info->whole, sizeof info->whole, "%s", bsd);
	if (!session || !(disk = DADiskCreateFromBSDName(kCFAllocatorDefault, session, bsd)))
		return;
	if ((desc = DADiskCopyDescription(disk))) {
		char protocol[32];
		info->known = true;
		info->external = !cf_true(desc, kDADiskDescriptionDeviceInternalKey) ||
				 cf_true(desc, kDADiskDescriptionMediaRemovableKey);
		cf_text(CFDictionaryGetValue(desc, kDADiskDescriptionDeviceProtocolKey), protocol, sizeof protocol);
		info->image = strcmp(protocol, "Disk Image") == 0;
		cf_text(CFDictionaryGetValue(desc, kDADiskDescriptionVolumeNameKey), info->label, sizeof info->label);
		CFRelease(desc);
	}
	if ((whole = DADiskCopyWholeDisk(disk))) {
		const char *name = DADiskGetBSDName(whole);
		if (name)
			snprintf(info->whole, sizeof info->whole, "%s", name);
		CFRelease(whole);
	}
	CFRelease(disk);
}

/* Which mount names a disk best: "/" first, then a volume people browse, then the rest. */
static int mount_rank(const struct statfs *m)
{
	if (strcmp(m->f_mntonname, "/") == 0)
		return 0;
	return (m->f_flags & (MNT_DONTBROWSE | MNT_RDONLY)) ? 2 : 1;
}

int lp_os_disks(struct lp_disk *out, int cap)
{
	char keys[LP_MAX_DISKS][32];
	int rank[LP_MAX_DISKS], n, count = 0, kept = 0;
	DASessionRef session;
	struct statfs *mnt;

	n = getmntinfo(&mnt, MNT_NOWAIT);
	if (n <= 0)
		return -1;
	if (cap > LP_MAX_DISKS)
		cap = LP_MAX_DISKS;
	session = DASessionCreate(kCFAllocatorDefault);
	for (int i = 0; i < n; i++) {
		const struct statfs *m = &mnt[i];
		struct volume_info info;
		const char *key;
		int r = mount_rank(m), at;

		if (!(m->f_flags & MNT_LOCAL) || !lp_local_fstype(m->f_fstypename) ||
		    strncmp(m->f_mntfromname, "/dev/", 5) != 0 || m->f_blocks == 0 || m->f_bfree > m->f_blocks)
			continue;
		volume_info(session, m->f_mntfromname + 5, &info);
		if (info.image)
			continue;
		/* APFS volumes share their container's space, so they are one disk. Other
		 * partitions (HFS+, exFAT, FAT) each have their own, even on one physical disk. */
		key = strcmp(m->f_fstypename, "apfs") == 0 ? info.whole : m->f_mntfromname + 5;
		for (at = 0; at < count && strcmp(keys[at], key) != 0; at++)
			;
		if (at == count) {
			if (count == cap)
				continue;
			memset(&out[at], 0, sizeof out[at]);
			snprintf(keys[at], sizeof keys[at], "%s", key);
			rank[at] = 3;
			count++;
		}
		/* The volumes of one APFS container all report the container's space. */
		if (r < rank[at] || (r == rank[at] && strlen(m->f_mntonname) < strlen(out[at].path))) {
			rank[at] = r;
			snprintf(out[at].path, sizeof out[at].path, "%s", m->f_mntonname);
			snprintf(out[at].name, sizeof out[at].name, "%s", m->f_mntonname);
			snprintf(out[at].fstype, sizeof out[at].fstype, "%s", m->f_fstypename);
			snprintf(out[at].label, sizeof out[at].label, "%s", info.label);
			out[at].external = info.known && info.external;
			out[at].total = (uint64_t)m->f_blocks * m->f_bsize;
			out[at].used = (uint64_t)(m->f_blocks - m->f_bfree) * m->f_bsize;
		}
	}
	if (session)
		CFRelease(session);
	/* Containers holding only system volumes (Preboot, VM, xarts) are not disks people choose. */
	for (int i = 0; i < count; i++) {
		if (rank[i] < 2)
			out[kept++] = out[i];
	}
	return kept;
}

static bool link_active(const char *name)
{
	struct ifmediareq ifmr;
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	bool up = false;

	if (s < 0)
		return false;
	memset(&ifmr, 0, sizeof ifmr);
	snprintf(ifmr.ifm_name, sizeof ifmr.ifm_name, "%s", name);
	if (ioctl(s, SIOCGIFMEDIA, &ifmr) == 0)
		up = (ifmr.ifm_status & IFM_AVALID) && (ifmr.ifm_status & IFM_ACTIVE);
	close(s);
	return up;
}

int lp_os_adapters(struct lp_adapter *out, int cap)
{
	char route[LP_IFNAME_SIZE] = "";
	CFArrayRef all = SCNetworkInterfaceCopyAll();
	bool have_route = false;
	int count = 0;

	if (lp_os_default_interface(route) != LP_ROUTE_FOUND)
		route[0] = '\0';
	for (CFIndex i = 0; all && i < CFArrayGetCount(all) && count < cap; i++) {
		SCNetworkInterfaceRef ifc = (SCNetworkInterfaceRef)CFArrayGetValueAtIndex(all, i);
		CFStringRef type = SCNetworkInterfaceGetInterfaceType(ifc);
		struct lp_adapter a;
		bool seen = false;

		memset(&a, 0, sizeof a);
		cf_text(SCNetworkInterfaceGetBSDName(ifc), a.name, sizeof a.name);
		if (!a.name[0] || !lp_valid_ifname(a.name))
			continue;
		cf_text(SCNetworkInterfaceGetLocalizedDisplayName(ifc), a.label, sizeof a.label);
		if (type && CFEqual(type, kSCNetworkInterfaceTypeIEEE80211))
			a.kind = LP_ADAPTER_WIFI;
		else if (type && CFEqual(type, kSCNetworkInterfaceTypeEthernet))
			a.kind = LP_ADAPTER_ETHERNET;
		else
			a.kind = LP_ADAPTER_OTHER;
		a.physical = a.kind != LP_ADAPTER_OTHER;
		if (!a.physical && strcmp(a.name, route) != 0)
			continue;
		for (int j = 0; j < count; j++)
			seen = seen || strcmp(out[j].name, a.name) == 0;
		if (seen)
			continue;
		a.up = link_active(a.name);
		have_route = have_route || strcmp(a.name, route) == 0;
		out[count++] = a;
	}
	if (all)
		CFRelease(all);
	/* A default route through a VPN or bridge: list it so it can be chosen. */
	if (route[0] && !have_route && count < cap) {
		memset(&out[count], 0, sizeof out[count]);
		snprintf(out[count].name, sizeof out[count].name, "%s", route);
		out[count].kind = LP_ADAPTER_OTHER;
		out[count].up = true;
		count++;
	}
	lp_sort_adapters(out, count);
	return count;
}
