#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <winioctl.h>
#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "collector.h"
#include "sources.h"

static PDH_HQUERY pdh_query;
static PDH_HCOUNTER pdh_swap;
static bool swap_ready;

int lp_os_init(void)
{
	if (PdhOpenQueryW(NULL, 0, &pdh_query) != ERROR_SUCCESS)
		return -1;
	swap_ready = PdhAddEnglishCounterW(pdh_query, L"\\Paging File(_Total)\\% Usage", 0, &pdh_swap) == ERROR_SUCCESS;
	return 0;
}

void lp_os_cleanup(void)
{
	if (pdh_query)
		PdhCloseQuery(pdh_query);
	pdh_query = NULL;
	swap_ready = false;
}

static uint64_t filetime(FILETIME ft)
{
	return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

/* Kernel time already includes idle time. */
int lp_os_cpu(struct lp_cpu *out)
{
	FILETIME idle, kernel, user;

	memset(out, 0, sizeof *out);
	if (!GetSystemTimes(&idle, &kernel, &user))
		return -1;
	out->field[0] = filetime(user);
	out->field[1] = filetime(kernel);
	out->idle = filetime(idle);
	out->ncpu = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
	return lp_cpu_finish(out);
}

int lp_os_memory(double *out)
{
	MEMORYSTATUSEX ms = {.dwLength = sizeof ms};

	if (!GlobalMemoryStatusEx(&ms))
		return -1;
	return lp_used_percent(ms.ullTotalPhys, ms.ullAvailPhys, out);
}

int lp_os_swap(double *out)
{
	PDH_FMT_COUNTERVALUE v;

	if (!swap_ready || PdhCollectQueryData(pdh_query) != ERROR_SUCCESS ||
	    PdhGetFormattedCounterValue(pdh_swap, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, NULL, &v) != ERROR_SUCCESS ||
	    v.CStatus != PDH_CSTATUS_VALID_DATA || v.doubleValue < 0 || v.doubleValue > 100)
		return -1;
	*out = v.doubleValue;
	return 0;
}

int lp_os_disk(const char *path, double *out)
{
	char root[LP_DISK_PATH_SIZE + 4];
	wchar_t wpath[LP_DISK_PATH_SIZE + 4];
	ULARGE_INTEGER total, free_bytes;
	const char *drive;

	if (strcmp(path, "/") == 0) {
		drive = getenv("SystemDrive");
		snprintf(root, sizeof root, "%s\\", drive && *drive ? drive : "C:");
	} else {
		snprintf(root, sizeof root, "%s", path);
		for (char *p = root; *p; p++) {
			if (*p == '/')
				*p = '\\';
		}
	}
	if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, root, -1, wpath, (int)(sizeof wpath / sizeof wpath[0])) ||
	    !GetDiskFreeSpaceExW(wpath, NULL, &total, &free_bytes))
		return -1;
	return lp_used_percent(total.QuadPart, free_bytes.QuadPart, out);
}

static bool interface_row(const NET_LUID *luid, MIB_IF_ROW2 *row)
{
	memset(row, 0, sizeof *row);
	row->InterfaceLuid = *luid;
	return GetIfEntry2(row) == NO_ERROR;
}

int lp_os_net(const char *ifname, uint64_t *id, uint64_t *rx, uint64_t *tx)
{
	wchar_t alias[IF_MAX_STRING_SIZE + 1];
	MIB_IF_ROW2 row;
	NET_LUID luid;

	if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ifname, -1, alias, IF_MAX_STRING_SIZE + 1) ||
	    ConvertInterfaceAliasToLuid(alias, &luid) != NO_ERROR || !interface_row(&luid, &row))
		return -1;
	*id = luid.Value;
	*rx = row.InOctets;
	*tx = row.OutOctets;
	return 0;
}

/* Effective route metric is the route metric plus the interface metric, as used by Windows itself. */
static enum lp_route_result default_route(ADDRESS_FAMILY family, char name[LP_IFNAME_SIZE])
{
	PMIB_IPFORWARD_TABLE2 table;
	NET_LUID best = {0};
	uint64_t best_metric = UINT64_MAX;
	bool ambiguous = false;
	wchar_t alias[IF_MAX_STRING_SIZE + 1];

	if (GetIpForwardTable2(family, &table) != NO_ERROR)
		return LP_ROUTE_NONE;
	for (ULONG i = 0; i < table->NumEntries; i++) {
		const MIB_IPFORWARD_ROW2 *r = &table->Table[i];
		MIB_IPINTERFACE_ROW ir = {0};
		MIB_IF_ROW2 row;
		uint64_t metric;

		if (r->DestinationPrefix.PrefixLength != 0)
			continue;
		ir.Family = family;
		ir.InterfaceLuid = r->InterfaceLuid;
		if (GetIpInterfaceEntry(&ir) != NO_ERROR || !interface_row(&r->InterfaceLuid, &row) ||
		    row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.OperStatus != IfOperStatusUp)
			continue;
		metric = (uint64_t)r->Metric + ir.Metric;
		if (metric < best_metric) {
			best_metric = metric;
			best = r->InterfaceLuid;
			ambiguous = false;
		} else if (metric == best_metric && r->InterfaceLuid.Value != best.Value) {
			ambiguous = true;
		}
	}
	FreeMibTable(table);
	if (best_metric == UINT64_MAX)
		return LP_ROUTE_NONE;
	if (ambiguous)
		return LP_ROUTE_AMBIGUOUS;
	if (ConvertInterfaceLuidToAlias(&best, alias, IF_MAX_STRING_SIZE + 1) != NO_ERROR ||
	    !WideCharToMultiByte(CP_UTF8, 0, alias, -1, name, LP_IFNAME_SIZE, NULL, NULL))
		return LP_ROUTE_NONE;
	return LP_ROUTE_FOUND;
}

enum lp_route_result lp_os_default_interface(char name[LP_IFNAME_SIZE])
{
	enum lp_route_result r = default_route(AF_INET, name);

	return r == LP_ROUTE_NONE ? default_route(AF_INET6, name) : r;
}

static void to_utf8(const wchar_t *w, char *out, size_t cap)
{
	if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL))
		out[0] = '\0';
}

/* USB disks and SD cards report themselves as fixed drives too. */
static bool usb_drive(wchar_t letter)
{
	wchar_t dev[] = L"\\\\.\\X:";
	STORAGE_PROPERTY_QUERY q;
	union {
		STORAGE_DEVICE_DESCRIPTOR d;
		char raw[1024];
	} buf;
	DWORD n = 0;
	HANDLE h;
	bool usb = false;

	dev[4] = letter;
	h = CreateFileW(dev, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return false;
	memset(&q, 0, sizeof q);
	q.PropertyId = StorageDeviceProperty;
	q.QueryType = PropertyStandardQuery;
	memset(&buf, 0, sizeof buf);
	if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &buf, sizeof buf, &n, NULL) &&
	    n >= offsetof(STORAGE_DEVICE_DESCRIPTOR, BusType) + sizeof buf.d.BusType)
		usb = buf.d.BusType == BusTypeUsb || (int)buf.d.BusType == 12 /* SD */ || (int)buf.d.BusType == 13 /* MMC */;
	CloseHandle(h);
	return usb;
}

int lp_os_disks(struct lp_disk *out, int cap)
{
	wchar_t drives[256], volumes[LP_MAX_DISKS][64];
	const char *sysdrive = getenv("SystemDrive");
	char sys = sysdrive && sysdrive[0] && sysdrive[1] == ':' ? (char)toupper((unsigned char)sysdrive[0]) : 'C';
	DWORD n = GetLogicalDriveStringsW(255, drives);
	UINT old_mode;
	int count = 0;

	if (n == 0 || n > 255)
		return -1;
	if (cap > LP_MAX_DISKS)
		cap = LP_MAX_DISKS;
	/* An empty card reader must fail quietly, not show "no disk in drive" on the console. */
	old_mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
	for (const wchar_t *root = drives; *root && count < cap; root += wcslen(root) + 1) {
		UINT type = GetDriveTypeW(root);
		wchar_t volume[64], label[48], fs[16], dev[3] = {root[0], L':', L'\0'}, target[300];
		ULARGE_INTEGER total, free_bytes;
		struct lp_disk *d = &out[count];
		bool seen = false;

		if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE)
			continue;
		/* A subst drive is a folder of another drive: counted there already. */
		if (QueryDosDeviceW(dev, target, 300) && wcsncmp(target, L"\\??\\", 4) == 0)
			continue;
		/* Fails for an empty card reader. */
		if (!GetVolumeInformationW(root, label, 48, NULL, NULL, NULL, fs, 16) ||
		    !GetDiskFreeSpaceExW(root, NULL, &total, &free_bytes) || total.QuadPart == 0 ||
		    free_bytes.QuadPart > total.QuadPart)
			continue;
		if (!GetVolumeNameForVolumeMountPointW(root, volume, 64))
			volume[0] = L'\0';
		for (int i = 0; i < count; i++)
			seen = seen || (volume[0] && wcscmp(volumes[i], volume) == 0);
		if (seen)
			continue;
		memset(d, 0, sizeof *d);
		to_utf8(root, d->path, sizeof d->path);
		snprintf(d->name, sizeof d->name, "%c:", (char)toupper((unsigned char)d->path[0]));
		/* The system drive is "/", the server's default, so it keeps its meaning. */
		if (d->name[0] == sys)
			snprintf(d->path, sizeof d->path, "/");
		to_utf8(label, d->label, sizeof d->label);
		to_utf8(fs, d->fstype, sizeof d->fstype);
		for (char *c = d->fstype; *c; c++)
			*c = (char)tolower((unsigned char)*c);
		d->external = type == DRIVE_REMOVABLE || usb_drive(root[0]);
		d->total = total.QuadPart;
		d->used = total.QuadPart - free_bytes.QuadPart;
		wcscpy(volumes[count], volume);
		count++;
	}
	SetErrorMode(old_mode);
	return count;
}

int lp_os_adapters(struct lp_adapter *out, int cap)
{
	char route[LP_IFNAME_SIZE] = "";
	PMIB_IF_TABLE2 table;
	int count = 0;

	if (lp_os_default_interface(route) != LP_ROUTE_FOUND)
		route[0] = '\0';
	if (GetIfTable2(&table) != NO_ERROR)
		return -1;
	for (ULONG i = 0; i < table->NumEntries && count < cap; i++) {
		const MIB_IF_ROW2 *r = &table->Table[i];
		wchar_t alias[IF_MAX_STRING_SIZE + 1];
		struct lp_adapter a;
		bool seen = false;

		if (r->InterfaceAndOperStatusFlags.FilterInterface || r->Type == IF_TYPE_SOFTWARE_LOOPBACK ||
		    ConvertInterfaceLuidToAlias(&r->InterfaceLuid, alias, IF_MAX_STRING_SIZE + 1) != NO_ERROR)
			continue;
		memset(&a, 0, sizeof a);
		to_utf8(alias, a.name, sizeof a.name);
		if (!a.name[0])
			continue;
		to_utf8(r->Description, a.label, sizeof a.label);
		a.kind = r->Type == IF_TYPE_IEEE80211	      ? LP_ADAPTER_WIFI
			 : r->Type == IF_TYPE_ETHERNET_CSMACD ? LP_ADAPTER_ETHERNET
							      : LP_ADAPTER_OTHER;
		a.physical = r->InterfaceAndOperStatusFlags.HardwareInterface && a.kind != LP_ADAPTER_OTHER;
		a.up = r->OperStatus == IfOperStatusUp;
		if (!a.physical && strcmp(a.name, route) != 0)
			continue;
		for (int j = 0; j < count; j++)
			seen = seen || strcmp(out[j].name, a.name) == 0;
		if (!seen)
			out[count++] = a;
	}
	FreeMibTable(table);
	lp_sort_adapters(out, count);
	return count;
}
