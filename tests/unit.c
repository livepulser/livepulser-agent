#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#include <sddl.h>
#define access _access
#define F_OK 0
#else
#include <unistd.h>
#endif

#include "cJSON.h"
#include "config.h"
#include "metrics.h"
#include "options.h"
#include "picker.h"
#include "platform.h"
#include "policy.h"
#include "procfs.h"
#include "protocol.h"
#include "rules.h"
#include "sources.h"
#include "state.h"

#ifdef _WIN32
#define TEST_DISK "D:/data"
#define TEST_DIR "C:\\ProgramData\\LivePulser"
#else
#define TEST_DISK "/var"
#define TEST_DIR "/etc/livepulser-agent"
#endif

static int failures, checks;

#define CHECK(cond)                                                              \
	do {                                                                     \
		checks++;                                                        \
		if (!(cond)) {                                                   \
			failures++;                                              \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
		}                                                                \
	} while (0)

#define CLOSE_TO(a, b) CHECK(fabs((a) - (b)) < 1e-6)

static FILE *fixture(const char *name)
{
	char path[256];
	FILE *f;

	snprintf(path, sizeof path, "fixtures/proc/%s", name);
	f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "missing fixture %s\n", path);
		exit(2);
	}
	return f;
}

static void read_stat(const char *name, struct lp_cpu *cpu, int expect)
{
	FILE *f = fixture(name);
	CHECK(lp_parse_stat(f, cpu) == expect);
	fclose(f);
}

static void test_cpu(void)
{
	struct lp_cpu a, b, c;
	double pct;

	read_stat("stat_a", &a, 0);
	read_stat("stat_b", &b, 0);
	CHECK(a.ncpu == 2);
	CHECK(a.total == 9860);
	CHECK(lp_cpu_percent(&a, &b, &pct) == 0);
	CLOSE_TO(pct, 40.0);
	CHECK(lp_cpu_percent(&a, &a, &pct) == -1);
	CHECK(lp_cpu_percent(&b, &a, &pct) == -1);

	read_stat("stat_iowait_drop", &c, 0);
	CHECK(lp_cpu_percent(&a, &c, &pct) == 0);
	CLOSE_TO(pct, 100.0 * 400 / 970);

	read_stat("stat_hotplug", &c, 0);
	CHECK(lp_cpu_percent(&a, &c, &pct) == -1);
	read_stat("stat_reset", &c, 0);
	CHECK(lp_cpu_percent(&a, &c, &pct) == -1);
	read_stat("meminfo", &c, -1);
}

static void test_memory(void)
{
	struct lp_meminfo m;
	double pct;
	FILE *f = fixture("meminfo");

	CHECK(lp_parse_meminfo(f, &m) == 0);
	fclose(f);
	CHECK(lp_memory_percent(&m, &pct) == 0);
	CLOSE_TO(pct, 25.0);
	CHECK(lp_swap_percent(&m, &pct) == 0);
	CLOSE_TO(pct, 25.0);

	f = fixture("meminfo_noavail");
	CHECK(lp_parse_meminfo(f, &m) == 0);
	fclose(f);
	CHECK(lp_memory_percent(&m, &pct) == -1);
	CHECK(lp_swap_percent(&m, &pct) == -1);
}

static void test_network(void)
{
	uint64_t rx = 0, tx = 0;
	double rate;
	char name[LP_IFNAME_SIZE] = "";
	FILE *f = fixture("net_dev");

	CHECK(lp_parse_netdev(f, "eth0", &rx, &tx) == 0);
	CHECK(rx == 1000000 && tx == 400000);
	rewind(f);
	CHECK(lp_parse_netdev(f, "docker0", &rx, &tx) == 0);
	CHECK(rx == 0 && tx == 0);
	rewind(f);
	CHECK(lp_parse_netdev(f, "eth", &rx, &tx) == -1);
	fclose(f);

	CHECK(lp_rate(1000, 61000, 60000, &rate) == 0);
	CLOSE_TO(rate, 1000.0);
	CHECK(lp_rate(5000, 1000, 60000, &rate) == -1);
	CHECK(lp_rate(0, 1000, 0, &rate) == -1);

	f = fixture("route_default");
	CHECK(lp_route_v4(f, name) == LP_ROUTE_FOUND);
	CHECK(strcmp(name, "eth0") == 0);
	fclose(f);
	f = fixture("route_ambiguous");
	CHECK(lp_route_v4(f, name) == LP_ROUTE_AMBIGUOUS);
	fclose(f);
	f = fixture("route_none");
	CHECK(lp_route_v4(f, name) == LP_ROUTE_NONE);
	fclose(f);
	f = fixture("ipv6_route");
	CHECK(lp_route_v6(f, name) == LP_ROUTE_FOUND);
	CHECK(strcmp(name, "ens3") == 0);
	fclose(f);

}

static void test_platform(void)
{
	struct lp_clock a, b;
	struct tm tm;

	CHECK(lp_valid_ifname("eth0"));
	CHECK(!lp_valid_ifname(""));
#ifdef _WIN32
	CHECK(lp_valid_ifname("Ethernet 2"));
	CHECK(lp_valid_disk_path("/"));
	CHECK(lp_valid_disk_path("C:\\"));
	CHECK(lp_valid_disk_path("d:/data"));
	CHECK(!lp_valid_disk_path("/var"));
	CHECK(!lp_valid_disk_path("C:"));
	CHECK(lp_path_is_absolute("C:\\ProgramData\\LivePulser\\agent.conf"));
	CHECK(!lp_path_is_absolute("agent.conf"));
#else
	CHECK(lp_valid_ifname("enp0s31f6.100"));
	CHECK(!lp_valid_ifname("a/b"));
	CHECK(!lp_valid_ifname(".."));
	CHECK(!lp_valid_ifname("sixteen-chars-xx"));
	CHECK(lp_valid_disk_path("/var"));
	CHECK(!lp_valid_disk_path("C:\\"));
	CHECK(lp_path_is_absolute("/etc/livepulser-agent/agent.conf"));
#endif
	lp_clock_now(&a);
	lp_clock_now(&b);
	CHECK(b.mono_ms >= a.mono_ms && a.mono_ms > 0 && a.boot_ms > 0);
	CHECK(a.real_ms > 1700000000000LL);
	CHECK(lp_gmtime(1791882000, &tm) && tm.tm_year == 126 && tm.tm_mon == 9 && tm.tm_mday == 13);
	CHECK(strcmp(lp_os_name(), "") != 0 && strlen(lp_arch()) > 0);

	CHECK(lp_parse_http_date("Tue, 13 Oct 2026 09:00:00 GMT") == 1791882000);
	CHECK(lp_parse_http_date("Thu, 01 Jan 1970 00:00:00 GMT") == 0);
	CHECK(lp_parse_http_date("Tue, 13 Foo 2026 09:00:00 GMT") == -1);
	CHECK(lp_parse_http_date("Tue, 13 Oct 2026 09:00:00 UTC") == -1);
	CHECK(lp_parse_retry_after("60", 0) == 60);
	CHECK(lp_parse_retry_after("Tue, 13 Oct 2026 09:01:00 GMT", 1791882000) == 60);
	CHECK(lp_parse_retry_after("Tue, 13 Oct 2026 08:00:00 GMT", 1791882000) == 0);
	CHECK(lp_parse_retry_after("soon", 0) == -1);
}

static void test_disk(void)
{
	double pct;

	CHECK(lp_used_percent(1000, 250, &pct) == 0);
	CLOSE_TO(pct, 75.0);
	CHECK(lp_used_percent(0, 0, &pct) == -1);
	CHECK(lp_used_percent(10, 11, &pct) == -1);
}

static const char *valid_config =
	"{\"schema_version\":2,\"config_version\":2,\"report_interval_seconds\":60,\"sample_seconds\":10,"
	"\"settings\":{\"cpu\":80,\"memory\":80,\"network\":{\"upload\":10240,\"download\":102400},"
	"\"disk_path\":\"" TEST_DISK "\",\"network_interface\":\"\"},"
	"\"thresholds\":{\"cpu_percent\":80,\"network_rx_bytes_per_second\":102400},"
	"\"rules\":{\"breach_seconds\":30,\"recovery_seconds\":60,\"recovery_margin\":2},"
	"\"offline_after_seconds\":210,\"active\":true,\"future_field\":{\"x\":[1,2]}}";

#define CFG(extra) "{\"schema_version\":2,\"config_version\":5,\"report_interval_seconds\":60,\"sample_seconds\":10," \
	"\"settings\":{},\"thresholds\":{},\"rules\":{\"breach_seconds\":30,\"recovery_seconds\":60,\"recovery_margin\":0}," \
	"\"active\":true" extra "}"

static enum lp_config_result parse(const char *json, struct lp_config *c)
{
	char err[160];
	return lp_config_parse(json, strlen(json), c, err, sizeof err);
}

static void test_config(void)
{
	struct lp_config c, d;
	char big[LP_MAX_CONFIG_BYTES + 2];

	CHECK(parse(valid_config, &c) == LP_CONFIG_OK);
	CHECK(c.config_version == 2 && c.interval_s == 60 && c.sample_s == 10 && c.offline_after_s == 210 && c.active);
	CHECK(strcmp(c.disk_path, TEST_DISK) == 0 && c.disk_path_valid);
	CHECK(!c.interface_explicit);
	CHECK(c.has_threshold[0] && c.threshold[0] == 80 && !c.has_threshold[1] && c.has_threshold[5] && c.threshold[5] == 102400);
	CHECK(c.breach_s == 30 && c.recovery_s == 60 && c.recovery_margin == 2);

	CHECK(parse(CFG(""), &d) == LP_CONFIG_OK);
	CHECK(strcmp(d.disk_path, "/") == 0 && d.offline_after_s == 210);
	d.sample_s = 20;
	CHECK(lp_config_changes_window(&c, &d));
	d = c;
	d.config_version = 9;
	d.threshold[0] = 50;
	CHECK(!lp_config_changes_window(&c, &d));

	CHECK(parse("{\"schema_version\":2,\"config_version\":5,\"report_interval_seconds\":60,\"sample_seconds\":10,"
		    "\"settings\":{\"network_interface\":\"bad\\nname\",\"disk_path\":\"relative\"},\"thresholds\":{},"
		    "\"rules\":{\"breach_seconds\":30,\"recovery_seconds\":60,\"recovery_margin\":0},\"active\":true}", &d) == LP_CONFIG_OK);
	CHECK(d.interface_explicit && !d.interface_valid && !d.disk_path_valid);

	CHECK(parse("{\"schema_version\":1,\"config_version\":1}", &d) == LP_CONFIG_UNSUPPORTED);
	CHECK(parse("{\"schema_version\":3,\"config_version\":1}", &d) == LP_CONFIG_UNSUPPORTED);
	CHECK(parse(CFG(",\"x\":1"), &d) == LP_CONFIG_OK);
	CHECK(parse("{\"schema_version\":2,\"config_version\":0,\"report_interval_seconds\":60,\"sample_seconds\":10,\"settings\":{},\"thresholds\":{},\"rules\":{\"breach_seconds\":30,\"recovery_seconds\":60,\"recovery_margin\":0},\"active\":true}", &d) == LP_CONFIG_INVALID);
	CHECK(parse("{\"schema_version\":2,\"config_version\":1,\"report_interval_seconds\":60,\"sample_seconds\":61,\"settings\":{},\"thresholds\":{},\"rules\":{\"breach_seconds\":30,\"recovery_seconds\":60,\"recovery_margin\":0},\"active\":true}", &d) == LP_CONFIG_INVALID);
	CHECK(parse("{\"schema_version\":2,\"config_version\":1,\"report_interval_seconds\":60,\"sample_seconds\":10,\"settings\":{},\"thresholds\":{},\"active\":true}", &d) == LP_CONFIG_INVALID);
	CHECK(parse("{\"schema_version\":2,\"config_version\":1,\"report_interval_seconds\":60,\"sample_seconds\":10,\"settings\":{},\"thresholds\":{\"cpu_percent\":\"80\"},\"rules\":{\"breach_seconds\":30,\"recovery_seconds\":60,\"recovery_margin\":0},\"active\":true}", &d) == LP_CONFIG_INVALID);
	CHECK(parse("{\"schema_version\":2,\"config_version\":1,\"report_interval_seconds\":3601,\"sample_seconds\":10,\"settings\":{},\"thresholds\":{},\"rules\":{\"breach_seconds\":30,\"recovery_seconds\":60,\"recovery_margin\":0},\"active\":true}", &d) == LP_CONFIG_INVALID);
	CHECK(parse("{\"schema_version\":2,\"config_version\":1,\"report_interval_seconds\":60,\"sample_seconds\":10,\"settings\":{},\"thresholds\":{},\"rules\":{\"breach_seconds\":30,\"recovery_seconds\":60,\"recovery_margin\":0},\"active\":1}", &d) == LP_CONFIG_INVALID);
	CHECK(parse("{\"schema_version\":2,\"config_version\":1e400}", &d) == LP_CONFIG_INVALID);
	CHECK(parse("not json", &d) == LP_CONFIG_INVALID);
	CHECK(parse("[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]", &d) == LP_CONFIG_INVALID);
	memset(big, ' ', sizeof big - 1);
	big[sizeof big - 1] = '\0';
	CHECK(parse(big, &d) == LP_CONFIG_INVALID);
}

static struct lp_sample sample_at(int64_t end_ms, double cpu)
{
	struct lp_sample s = {.end_ms = end_ms, .duration_ms = 10000};

	/* Everything but the fullest-disk column, which only Overall measures. */
	for (int i = 0; i < LP_M_DISK_MAX; i++) {
		s.metrics.ok[i] = true;
		s.metrics.value[i] = 10;
	}
	s.metrics.value[LP_M_CPU] = cpu;
	return s;
}

static void test_report(void)
{
	struct lp_sample samples[LP_MAX_SAMPLES];
	struct lp_report r = {.boot_id = "9d1c5aef-19be-4801-bb24-ac611f4c0d6d", .sequence = 42, .config_version = 2,
			      .trigger = "interval", .arch = "arm64", .samples = samples, .count = 2};
	char buf[LP_MAX_REPORT_BYTES + 1];
	size_t len;
	cJSON *doc, *list, *first;

	samples[0] = sample_at(1791882010000LL, 24.5);
	samples[0].metrics.value[LP_M_DISK] = NAN;
	samples[0].metrics.ok[LP_M_SWAP] = false;
	samples[0].metrics.value[LP_M_NET_TX] = 1500.4;
	samples[0].metrics.value[LP_M_NET_RX] = 2e12;
	samples[1] = sample_at(1791882020000LL, 30);

	CHECK(lp_report_write(&r, buf, sizeof buf, &len) == 0);
	CHECK(len == strlen(buf) && len < LP_MAX_REPORT_BYTES);
	doc = cJSON_Parse(buf);
	CHECK(doc != NULL);
	if (doc) {
		CHECK(cJSON_GetArraySize(doc) == 8);
		CHECK(cJSON_GetObjectItem(doc, "schema_version")->valuedouble == 2);
		CHECK(cJSON_GetObjectItem(doc, "start_ms")->valuedouble == 1791882000000.0);
		CHECK(strcmp(cJSON_GetObjectItem(doc, "trigger")->valuestring, "interval") == 0);
		list = cJSON_GetObjectItem(doc, "samples");
		CHECK(cJSON_GetArraySize(list) == 2);
		first = cJSON_GetArrayItem(list, 0);
		CHECK(cJSON_GetArraySize(first) == 8);
		CHECK(cJSON_GetArrayItem(first, 0)->valuedouble == 10000 && cJSON_GetArrayItem(first, 1)->valuedouble == 10000);
		CLOSE_TO(cJSON_GetArrayItem(first, 2)->valuedouble, 24.5);
		CHECK(cJSON_IsNull(cJSON_GetArrayItem(first, 4)));
		CHECK(cJSON_IsNull(cJSON_GetArrayItem(first, 5)));
		CLOSE_TO(cJSON_GetArrayItem(first, 6)->valuedouble, 1500);
		CHECK(cJSON_IsNull(cJSON_GetArrayItem(first, 7)));
		CHECK(cJSON_GetArrayItem(cJSON_GetArrayItem(list, 1), 0)->valuedouble == 20000);
		CHECK(strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(doc, "agent"), "name")->valuestring, "livepulser-agent") == 0);
		cJSON_Delete(doc);
	}

	for (int i = 0; i < LP_MAX_SAMPLES; i++) {
		samples[i] = sample_at(1791882010000LL + i * 10000LL, 99.99);
		samples[i].metrics.value[LP_M_NET_TX] = samples[i].metrics.value[LP_M_NET_RX] = 999999999999;
	}
	r.count = LP_MAX_SAMPLES;
	CHECK(lp_report_write(&r, buf, sizeof buf, &len) == 0);
	CHECK(len <= LP_MAX_REPORT_BYTES);
	r.count = LP_MAX_SAMPLES + 1;
	CHECK(lp_report_write(&r, buf, sizeof buf, &len) == -1);
	r.count = 0;
	CHECK(lp_report_write(&r, buf, sizeof buf, &len) == -1);
	r.count = 2;
	CHECK(lp_report_write(&r, buf, 64, &len) == -1);
	r.sequence = LP_MAX_SEQUENCE + 1;
	CHECK(lp_report_write(&r, buf, sizeof buf, &len) == -1);
}

static void test_rules(void)
{
	struct lp_config c;
	struct lp_rules r;
	struct lp_sample s;
	int64_t t = 1000000;

	CHECK(parse(valid_config, &c) == LP_CONFIG_OK);
	c.recovery_margin = 0;
	memset(&r, 0, sizeof r);
	s = sample_at(t += 10000, 90);
	CHECK(lp_rules_feed(&r, &c, &s) == LP_RULE_NONE);
	s = sample_at(t += 10000, 90);
	CHECK(lp_rules_feed(&r, &c, &s) == LP_RULE_NONE);
	s = sample_at(t += 10000, 90);
	CHECK(lp_rules_feed(&r, &c, &s) == LP_RULE_BREACH);
	CHECK(r.alerting && r.cause[LP_M_CPU]);
	s = sample_at(t += 10000, 95);
	CHECK(lp_rules_feed(&r, &c, &s) == LP_RULE_NONE);
	for (int i = 0; i < 5; i++) {
		s = sample_at(t += 10000, 79);
		CHECK(lp_rules_feed(&r, &c, &s) == LP_RULE_NONE);
	}
	s = sample_at(t += 10000, 79);
	CHECK(lp_rules_feed(&r, &c, &s) == LP_RULE_RECOVERY);
	CHECK(!r.alerting);
	CHECK(lp_rules_feed(&r, &c, &s) == LP_RULE_NONE);

	memset(&r, 0, sizeof r);
	s = sample_at(t += 10000, 90);
	lp_rules_feed(&r, &c, &s);
	s = sample_at(t += 10000, 90);
	lp_rules_feed(&r, &c, &s);
	s = sample_at(t += 60000, 90);
	CHECK(lp_rules_feed(&r, &c, &s) == LP_RULE_NONE);

	/* Time above an old threshold does not count toward a new one. */
	struct lp_config raised = c;
	raised.threshold[LP_M_CPU] = 90;
	memset(&r, 0, sizeof r);
	s = sample_at(t += 10000, 85);
	lp_rules_feed(&r, &c, &s);
	s = sample_at(t += 10000, 85);
	lp_rules_feed(&r, &c, &s);
	lp_rules_rebase(&r, &c, &raised);
	s = sample_at(t += 10000, 95);
	CHECK(lp_rules_feed(&r, &raised, &s) == LP_RULE_NONE);
	s = sample_at(t += 10000, 95);
	CHECK(lp_rules_feed(&r, &raised, &s) == LP_RULE_NONE);
	s = sample_at(t += 10000, 95);
	CHECK(lp_rules_feed(&r, &raised, &s) == LP_RULE_BREACH);

	/* A margin change restarts recovery but keeps the alert. */
	struct lp_config margin = raised;
	margin.recovery_margin = 5;
	for (int i = 0; i < 3; i++) {
		s = sample_at(t += 10000, 70);
		CHECK(lp_rules_feed(&r, &raised, &s) == LP_RULE_NONE);
	}
	lp_rules_rebase(&r, &raised, &margin);
	CHECK(r.alerting && r.cause[LP_M_CPU] && !r.below_since[LP_M_CPU]);
	for (int i = 0; i < 5; i++) {
		s = sample_at(t += 10000, 70);
		CHECK(lp_rules_feed(&r, &margin, &s) == LP_RULE_NONE);
	}
	s = sample_at(t += 10000, 70);
	CHECK(lp_rules_feed(&r, &margin, &s) == LP_RULE_RECOVERY);
}

static void test_options(void)
{
	struct lp_options o;
	char err[256];
	const char *ok = "# comment\n endpoint = https://rs.livepulser.com/ \nmonitor_id=6F1C2E9A-4B7D-4C3E-8A5F-0D2B9E7C1A34\n"
			 "api_key_file=" TEST_DIR "/api-key\nstate_dir=" TEST_DIR "/state\n";

	CHECK(lp_options_parse(ok, strlen(ok), &o, err, sizeof err) == 0);
	CHECK(strcmp(o.endpoint, "https://rs.livepulser.com") == 0);
	CHECK(strcmp(o.monitor_id, "6f1c2e9a-4b7d-4c3e-8a5f-0d2b9e7c1a34") == 0);
	CHECK(o.proxy[0] == '\0');

#define BAD(text) CHECK(lp_options_parse(text, strlen(text), &o, err, sizeof err) == -1)
	BAD("endpoint=http://rs.livepulser.com\n");
	BAD("endpoint=https://rs.livepulser.com/v1\n");
	BAD("endpoint=https://user@rs.livepulser.com\n");
	BAD("endpoint=ftp://rs.livepulser.com\n");
	BAD("monitor_id=not-a-uuid\n");
	BAD("api_key_file=relative/path\n");
	BAD("unknown=1\n");
	BAD("endpoint\n");
	BAD("endpoint=https://a\nendpoint=https://b\n");
#undef BAD
	CHECK(lp_options_parse("endpoint=http://127.0.0.1:8080\n", 31, &o, err, sizeof err) == 0);
	const char *bom = "\xEF\xBB\xBF" "endpoint=https://rs.livepulser.com\r\n";
	CHECK(lp_options_parse(bom, strlen(bom), &o, err, sizeof err) == 0);
	CHECK(strcmp(o.endpoint, "https://rs.livepulser.com") == 0);
}

static void write_file(const char *path, const char *text, int mode)
{
	FILE *f = fopen(path, "wb");

	if (!f || fwrite(text, 1, strlen(text), f) != strlen(text))
		exit(2);
	fclose(f);
#ifdef _WIN32
	char sddl[256], user[128] = "", *sid = NULL;
	PSECURITY_DESCRIPTOR sd;
	HANDLE token;
	DWORD size;

	if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
		if (GetTokenInformation(token, TokenUser, user, sizeof user, &size))
			ConvertSidToStringSidA(((TOKEN_USER *)(void *)user)->User.Sid, &sid);
		CloseHandle(token);
	}
	if (!sid)
		exit(2);
	snprintf(sddl, sizeof sddl, "D:P(A;;FA;;;%s)%s", sid, mode & 0044 ? "(A;;FR;;;WD)" : "");
	LocalFree(sid);
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl, SDDL_REVISION_1, &sd, NULL) ||
	    !SetFileSecurityA(path, DACL_SECURITY_INFORMATION, sd))
		exit(2);
	LocalFree(sd);
#else
	chmod(path, (mode_t)mode);
#endif
}

static void test_api_key(const char *dir)
{
	char path[512], key[LP_API_KEY_LEN + 1] = "", err[256];

	snprintf(path, sizeof path, "%s/key", dir);
	write_file(path, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ0123-_6\n", 0600);
	if (lp_api_key_load(path, key, err, sizeof err) != 0)
		fprintf(stderr, "api key load: %s\n", err);
	CHECK(strcmp(key, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ0123-_6") == 0);
	write_file(path, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ0123-_6\n", 0644);
	CHECK(lp_api_key_load(path, key, err, sizeof err) == -1);
	write_file(path, "short\n", 0600);
	CHECK(lp_api_key_load(path, key, err, sizeof err) == -1);
	write_file(path, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ0123+/6\n", 0600);
	CHECK(lp_api_key_load(path, key, err, sizeof err) == -1);
}

static void test_state(const char *dir)
{
	struct lp_state s, other;
	char err[256], boot[LP_UUID_LEN + 1], path[512];
	int64_t seq = 0;
	const char *monitor = "6f1c2e9a-4b7d-4c3e-8a5f-0d2b9e7c1a34";

	CHECK(lp_state_open(&s, dir, monitor, "https://rs.livepulser.com", err, sizeof err) == LP_STATE_OK);
	CHECK(s.new_session && !s.recovered_corrupt);
	CHECK(lp_valid_uuid(s.boot_id));
	memcpy(boot, s.boot_id, sizeof boot);
	CHECK(lp_state_open(&other, dir, monitor, "https://rs.livepulser.com", err, sizeof err) == LP_STATE_LOCKED);
	CHECK(lp_state_take_sequence(&s, &seq, err, sizeof err) == 0 && seq == 1);
	CHECK(s.reserved_through == LP_STATE_BLOCK);
	for (int i = 0; i < LP_STATE_BLOCK; i++)
		CHECK(lp_state_take_sequence(&s, &seq, err, sizeof err) == 0);
	CHECK(seq == LP_STATE_BLOCK + 1 && s.reserved_through == 2 * LP_STATE_BLOCK);
	lp_state_close(&s);

	CHECK(lp_state_open(&s, dir, monitor, "https://rs.livepulser.com", err, sizeof err) == LP_STATE_OK);
	CHECK(!s.new_session && strcmp(s.boot_id, boot) == 0);
	CHECK(lp_state_take_sequence(&s, &seq, err, sizeof err) == 0 && seq == 2 * LP_STATE_BLOCK + 1);
	CHECK(lp_state_new_session(&s, err, sizeof err) == 0);
	CHECK(strcmp(s.boot_id, boot) != 0 && s.next_sequence == 1);
	CHECK(lp_state_take_sequence(&s, &seq, err, sizeof err) == 0 && seq == 1);
	memcpy(boot, s.boot_id, sizeof boot);
	lp_state_close(&s);
	CHECK(lp_state_open(&s, dir, monitor, "https://rs.livepulser.com", err, sizeof err) == LP_STATE_OK);
	CHECK(!s.new_session && strcmp(s.boot_id, boot) == 0 && s.next_sequence == LP_STATE_BLOCK + 1);
	lp_state_close(&s);

	CHECK(lp_state_open(&s, dir, "11111111-2222-4333-8444-555555555555", "https://rs.livepulser.com", err, sizeof err) == LP_STATE_OK);
	CHECK(s.new_session && !s.recovered_corrupt && strcmp(s.boot_id, boot) != 0);
	lp_state_close(&s);

	snprintf(path, sizeof path, "%s/state", dir);
	write_file(path, "format_version=1\nboot_id=garbage\n", 0600);
	CHECK(lp_state_open(&s, dir, monitor, "https://rs.livepulser.com", err, sizeof err) == LP_STATE_OK);
	CHECK(s.new_session && s.recovered_corrupt && s.next_sequence == 1);
	lp_state_close(&s);
	snprintf(path, sizeof path, "%s/state.corrupt", dir);
	CHECK(access(path, F_OK) == 0);
}

static void test_policy(void)
{
	struct lp_guard g = {{0, 0}};
	struct lp_clock a = {1000, 1000, 1700000000000LL}, b;
	int64_t d;

	CHECK(lp_guard_next(&g, 100000) == 100000);
	lp_guard_record(&g, 100000);
	CHECK(lp_guard_next(&g, 101000) == 101000);
	lp_guard_record(&g, 101000);
	CHECK(lp_guard_next(&g, 102000) == 160000);
	CHECK(lp_guard_next(&g, 160000) == 160000);

	CHECK(lp_backoff_ms(1) >= 60000 && lp_backoff_ms(1) <= 65000);
	CHECK(lp_backoff_ms(2) >= 120000 && lp_backoff_ms(2) <= 125000);
	CHECK(lp_backoff_ms(3) >= 240000 && lp_backoff_ms(3) <= 245000);
	CHECK(lp_backoff_ms(9) >= 300000 && lp_backoff_ms(9) <= 305000);

	CHECK(lp_window_length_ms(60) == 60000);
	CHECK(lp_window_length_ms(3600) == 3599000);

	b = (struct lp_clock){61000, 61000, a.real_ms + 60000};
	CHECK(lp_window_check(60, &a, &b, &d) == LP_WINDOW_OK && d == 60000);
	b = (struct lp_clock){20000, 20000, a.real_ms + 19000};
	CHECK(lp_window_check(60, &a, &b, &d) == LP_WINDOW_TOO_SHORT);
	b = (struct lp_clock){100000, 100000, a.real_ms + 99000};
	CHECK(lp_window_check(60, &a, &b, &d) == LP_WINDOW_TOO_LONG);
	b = (struct lp_clock){1000 + 24000, 1000 + 24000, a.real_ms + 24000};
	CHECK(lp_window_check(10, &a, &b, &d) == LP_WINDOW_OK && d == 24000);
	b = (struct lp_clock){1000 + 26000, 1000 + 26000, a.real_ms + 26000};
	CHECK(lp_window_check(10, &a, &b, &d) == LP_WINDOW_TOO_LONG);
	b = (struct lp_clock){61000, 361000, a.real_ms + 360000};
	CHECK(lp_window_check(60, &a, &b, &d) == LP_WINDOW_SUSPENDED);
	b = (struct lp_clock){61000, 61000, a.real_ms + 3660000};
	CHECK(lp_window_check(60, &a, &b, &d) == LP_WINDOW_CLOCK_JUMP);
	b = (struct lp_clock){1000 + 3600001, -1, a.real_ms + 3600001};
	a.boot_ms = -1;
	CHECK(lp_window_check(3600, &a, &b, &d) == LP_WINDOW_TOO_LONG);

}

static void test_mounts(void)
{
	static struct lp_mount m[32];
	char key[80], text[32];
	FILE *f = fixture("mountinfo");
	int n = lp_parse_mountinfo(f, m, 32);

	fclose(f);
	/* sysfs, proc, tmpfs, squashfs, nfs4 and fuse.sshfs are not local disks. */
	CHECK(n == 12);
	CHECK(strcmp(m[0].path, "/") == 0 && strcmp(m[0].fstype, "ext4") == 0 && m[0].major == 8 && m[0].minor == 2);
	CHECK(!m[0].readonly && !m[0].bind);
	CHECK(strcmp(m[1].path, "/boot/efi") == 0 && strcmp(m[1].fstype, "vfat") == 0);
	CHECK(strcmp(m[2].path, "/data") == 0 && strcmp(m[2].source, "/dev/sdb1") == 0);
	/* A bind mount of a directory shares the disk of "/". */
	CHECK(strcmp(m[3].path, "/var/lib/docker") == 0 && m[3].bind);
	CHECK(lp_mount_space_key(&m[0], key, sizeof key) && strcmp(key, "dev:8:2") == 0);
	CHECK(lp_mount_space_key(&m[3], key, sizeof key) && strcmp(key, "dev:8:2") == 0);
	/* btrfs subvolumes have their own device numbers but one device. */
	CHECK(strcmp(m[4].path, "/home") == 0 && !m[4].bind);
	CHECK(lp_mount_space_key(&m[4], key, sizeof key) && strcmp(key, "btrfs:/dev/nvme0n1p3") == 0);
	CHECK(lp_mount_space_key(&m[5], key, sizeof key) && strcmp(key, "btrfs:/dev/nvme0n1p3") == 0);
	/* ZFS datasets share their pool. */
	CHECK(lp_mount_space_key(&m[6], key, sizeof key) && strcmp(key, "zfs:tank") == 0);
	CHECK(lp_mount_space_key(&m[7], key, sizeof key) && strcmp(key, "zfs:tank") == 0);
	CHECK(strcmp(m[8].path, "/mnt/my disk") == 0);
	/* Read-only means the filesystem's own flag, not a read-only mount (systemd's ProtectSystem). */
	CHECK(strcmp(m[9].path, "/mnt/ro") == 0 && m[9].readonly);
	CHECK(strcmp(m[10].path, "/mnt/backup") == 0 && !m[10].readonly);
	CHECK(strcmp(m[11].fstype, "fuseblk") == 0);
	/* The last line stops after the source: no superblock options, so it is skipped. */
	CHECK(n == 12 && strcmp(m[11].path, "/mnt/short") != 0);
	CHECK(lp_local_fstype("apfs") && lp_local_fstype("zfs") && !lp_local_fstype("tmpfs") && !lp_local_fstype("nfs"));

	lp_format_bytes(0, text, sizeof text);
	CHECK(strcmp(text, "0 B") == 0);
	lp_format_bytes(1536, text, sizeof text);
	CHECK(strcmp(text, "1.5 KB") == 0);
	lp_format_bytes(98ULL << 30, text, sizeof text);
	CHECK(strcmp(text, "98 GB") == 0);
	lp_format_bytes((uint64_t)(1.2 * (double)(1ULL << 40)), text, sizeof text);
	CHECK(strcmp(text, "1.2 TB") == 0);
}

static struct lp_mount zfs_mount(const char *path, const char *source, bool bind)
{
	struct lp_mount m;

	memset(&m, 0, sizeof m);
	snprintf(m.path, sizeof m.path, "%s", path);
	snprintf(m.fstype, sizeof m.fstype, "zfs");
	snprintf(m.source, sizeof m.source, "%s", source);
	m.bind = bind;
	return m;
}

static void test_merge_mounts(void)
{
	const uint64_t G = 1ULL << 30;
	/* A ZFS root as the service sees it: PrivateTmp= binds /tmp and /var/tmp from it. */
	struct lp_mount m[6] = {
		zfs_mount("/tmp", "rpool/ROOT/pve-1", true), zfs_mount("/", "rpool/ROOT/pve-1", false),
		zfs_mount("/var/tmp", "rpool/ROOT/pve-1", true), zfs_mount("/rpool/data", "rpool/data", false),
		zfs_mount("/srv", "rpool/data", true),
	};
	struct lp_mount_space s[6] = {
		{true, false, 100 * G, 20 * G}, {true, false, 100 * G, 20 * G}, {true, false, 100 * G, 20 * G},
		{true, false, 85 * G, 5 * G},   {true, false, 85 * G, 5 * G},
	};
	struct lp_disk d[4];
	int n;

	memset(&m[5], 0, sizeof m[5]);
	snprintf(m[5].path, sizeof m[5].path, "/data");
	snprintf(m[5].fstype, sizeof m[5].fstype, "ext4");
	m[5].major = 8;
	m[5].minor = 17;
	s[5] = (struct lp_mount_space){true, true, 100 * G, 10 * G};
	n = lp_merge_mounts(m, s, 6, d, 4);
	CHECK(n == 2);
	/* Each dataset once: 20 + 5 used, and the pool's 80 free. */
	CHECK(strcmp(d[0].path, "/") == 0 && strcmp(d[0].name, "/") == 0);
	CHECK(d[0].used == 25 * G && d[0].total == 105 * G);
	CHECK(strcmp(d[1].path, "/data") == 0 && d[1].external && d[1].used == 10 * G);
	/* A mount left out (read-only, statvfs failed) never counts. */
	s[3].measured = false;
	n = lp_merge_mounts(m, s, 6, d, 4);
	CHECK(n == 2 && d[0].used == 25 * G);
	s[4].measured = false;
	n = lp_merge_mounts(m, s, 6, d, 4);
	CHECK(n == 2 && d[0].used == 20 * G && d[0].total == 100 * G);
	/* Room for one disk: the first key wins, the rest are left out. */
	CHECK(lp_merge_mounts(m, s, 6, d, 1) == 1 && strcmp(d[0].path, "/") == 0);
}

static enum lp_pick_key decode(const char *in, bool final, size_t *used, struct lp_pick_event *ev)
{
	*used = lp_pick_decode(in, strlen(in), final, ev);
	return ev->key;
}

static void feed(struct lp_picker *p, enum lp_pick_key key)
{
	struct lp_pick_event ev = {key, 0, 0};
	lp_pick_feed(p, &ev);
}

static int row_of(const struct lp_picker *p, int target)
{
	for (int r = 0; r < LP_PICK_ROWS; r++) {
		if (p->row_target[r] == target)
			return r;
	}
	return -1;
}

static void test_picker(void)
{
	static struct lp_picker p;
	static char frame[64 * 1024];
	struct lp_pick_event ev;
	size_t used, len;

	CHECK(decode("\x1b[A", false, &used, &ev) == LP_KEY_UP && used == 3);
	CHECK(decode("\x1bOB", false, &used, &ev) == LP_KEY_DOWN && used == 3);
	CHECK(decode("\x1b[Z", false, &used, &ev) == LP_KEY_BACKTAB);
	CHECK(decode("\x1b[1~", false, &used, &ev) == LP_KEY_HOME && used == 4);
	CHECK(decode("\x1b[4~", false, &used, &ev) == LP_KEY_END);
	CHECK(decode("\x1b", false, &used, &ev) == LP_KEY_NONE && used == 0);
	CHECK(decode("\x1b", true, &used, &ev) == LP_KEY_ESC && used == 1);
	CHECK(decode("\x1b[<0;5", false, &used, &ev) == LP_KEY_NONE && used == 0);
	CHECK(decode("\x1b[<0;5;7M", false, &used, &ev) == LP_KEY_CLICK && used == 9 && ev.x == 4 && ev.y == 6);
	CHECK(decode("\x1b[<0;5;7m", false, &used, &ev) == LP_KEY_NONE && used == 9); /* release */
	CHECK(decode("\x1b[<32;5;7M", false, &used, &ev) == LP_KEY_NONE);              /* drag */
	CHECK(decode("\x1b[<2;5;7M", false, &used, &ev) == LP_KEY_NONE);               /* right button */
	/* X10 mouse (no SGR): all six bytes are one event, never Space, q or j. */
	CHECK(decode("\x1b[M Q%", false, &used, &ev) == LP_KEY_CLICK && used == 6 && ev.x == 48 && ev.y == 4);
	CHECK(decode("\x1b[M#Q%", false, &used, &ev) == LP_KEY_NONE && used == 6); /* release */
	CHECK(decode("\x1b[Ma!!", false, &used, &ev) == LP_KEY_WHEEL_DOWN && used == 6);
	CHECK(decode("\x1b[M q", false, &used, &ev) == LP_KEY_NONE && used == 0); /* wait for the rest */
	CHECK(decode("\x1b[M q", true, &used, &ev) == LP_KEY_NONE && used == 5);
	CHECK(decode("\x1b[<64;1;1M", false, &used, &ev) == LP_KEY_WHEEL_UP);
	CHECK(decode("\x1b[<65;1;1M", false, &used, &ev) == LP_KEY_WHEEL_DOWN);
	CHECK(decode("\r", false, &used, &ev) == LP_KEY_ENTER && used == 1);
	CHECK(decode("\t", false, &used, &ev) == LP_KEY_TAB);
	CHECK(decode(" ", false, &used, &ev) == LP_KEY_SPACE);
	CHECK(decode("\x03", false, &used, &ev) == LP_KEY_INTERRUPT);
	CHECK(decode("q", false, &used, &ev) == LP_KEY_ESC);
	CHECK(decode("x", false, &used, &ev) == LP_KEY_NONE && used == 1);

	memset(&p, 0, sizeof p);
	snprintf(p.title, sizeof p.title, "Title");
	p.ngroups = 2;
	snprintf(p.groups[0].title, sizeof p.groups[0].title, "Disk");
	p.groups[0].count = 3;
	p.groups[0].selected = 1;
	snprintf(p.groups[1].title, sizeof p.groups[1].title, "Network");
	p.groups[1].count = 2;
	for (int i = 0; i < 3; i++)
		snprintf(p.groups[0].items[i].name, sizeof p.groups[0].items[i].name, "disk%d", i);
	for (int i = 0; i < 2; i++)
		snprintf(p.groups[1].items[i].name, sizeof p.groups[1].items[i].name, "net%d", i);
	p.rows = 24;
	p.cols = 80;
	p.utf8 = true;
	lp_pick_init(&p);
	CHECK(p.state == LP_PICK_RUNNING && p.focus == 1); /* the chosen item of the first group */

	feed(&p, LP_KEY_DOWN);
	feed(&p, LP_KEY_SPACE);
	CHECK(p.groups[0].selected == 2 && p.focus == 2);
	feed(&p, LP_KEY_ENTER); /* chooses and moves to the next group */
	CHECK(p.groups[0].selected == 2 && p.focus == 3);
	feed(&p, LP_KEY_TAB); /* to Continue */
	CHECK(p.focus == 5);
	feed(&p, LP_KEY_RIGHT); /* to Cancel */
	CHECK(p.focus == 6);
	feed(&p, LP_KEY_BACKTAB);
	CHECK(p.focus == 5);
	feed(&p, LP_KEY_BACKTAB);
	CHECK(p.focus == 3);
	feed(&p, LP_KEY_HOME);
	CHECK(p.focus == 0);
	feed(&p, LP_KEY_UP);
	CHECK(p.focus == 0);

	len = lp_pick_render(&p, frame, sizeof frame);
	CHECK(len > 0 && len < sizeof frame && strstr(frame, "Title") && strstr(frame, "disk2"));
	CHECK(!strstr(frame, "\xe2\x80\x94")); /* no em dash on screen */
	/* A click chooses the item on that row; one on the buttons row acts on the button under it. */
	ev = (struct lp_pick_event){LP_KEY_CLICK, 5, row_of(&p, 4)};
	CHECK(ev.y > 0);
	lp_pick_feed(&p, &ev);
	CHECK(p.groups[1].selected == 1 && p.focus == 4 && p.state == LP_PICK_RUNNING);
	ev = (struct lp_pick_event){LP_KEY_CLICK, 0, 1}; /* the subtitle row: nothing */
	lp_pick_feed(&p, &ev);
	CHECK(p.focus == 4 && p.state == LP_PICK_RUNNING);
	ev = (struct lp_pick_event){LP_KEY_CLICK, p.button_x[0][0], row_of(&p, -2)};
	lp_pick_feed(&p, &ev);
	CHECK(p.state == LP_PICK_DONE);

	lp_pick_init(&p);
	feed(&p, LP_KEY_ESC);
	CHECK(p.state == LP_PICK_CANCELLED);
	lp_pick_init(&p);
	feed(&p, LP_KEY_INTERRUPT);
	CHECK(p.state == LP_PICK_INTERRUPTED);

	/* A window too short for everything scrolls to keep the focus in view. */
	lp_pick_init(&p);
	p.rows = 7;
	feed(&p, LP_KEY_END);
	lp_pick_render(&p, frame, sizeof frame);
	CHECK(row_of(&p, 4) >= 0 && row_of(&p, 0) < 0);
	p.rows = 3;
	len = lp_pick_render(&p, frame, sizeof frame);
	CHECK(strstr(frame, "larger") != NULL);
}

static struct lp_disk disk(const char *path, const char *name, uint64_t total, uint64_t used, bool external)
{
	struct lp_disk d;

	memset(&d, 0, sizeof d);
	snprintf(d.path, sizeof d.path, "%s", path);
	snprintf(d.name, sizeof d.name, "%s", name);
	snprintf(d.fstype, sizeof d.fstype, "ext4");
	d.total = total;
	d.used = used;
	d.external = external;
	return d;
}

#define CFG2(settings, thresholds) "{\"schema_version\":2,\"config_version\":5,\"report_interval_seconds\":60,\"sample_seconds\":10," \
	"\"settings\":" settings ",\"thresholds\":" thresholds ",\"rules\":{\"breach_seconds\":30,\"recovery_seconds\":60,\"recovery_margin\":0}," \
	"\"active\":true}"

static void test_overall(void)
{
	struct lp_disk d[5];
	struct lp_adapter ad[3];
	struct lp_sample samples[2];
	struct lp_report r = {.boot_id = "9d1c5aef-19be-4801-bb24-ac611f4c0d6d", .sequence = 7, .config_version = 3,
			      .trigger = "interval", .arch = "x86_64", .samples = samples, .count = 2};
	static struct lp_disk many[LP_MAX_DISKS];
	static char buf[LP_INVENTORY_MAX_BYTES + 1];
	struct lp_config c;
	double pct = 0, max = 0;
	size_t len;
	int at = -1;
	cJSON *doc, *list, *item;

	/* Text the server accepts. */
	CHECK(lp_clean_text("/mnt/my disk", 64));
	CHECK(lp_clean_text("Wi-Fi 2 \xc3\xa9\xe6\x97\xa5\xf0\x9f\x92\xbe", 64));
	CHECK(!lp_clean_text("a\tb", 64));
	CHECK(!lp_clean_text("a\x1b[31m", 64));
	CHECK(!lp_clean_text("\xc3", 64));
	CHECK(!lp_clean_text("\xc0\xaf", 64));      /* overlong '/' */
	CHECK(!lp_clean_text("\xed\xa0\x80", 64));  /* surrogate */
	CHECK(!lp_clean_text("\xe2\x80\xa8", 64));  /* U+2028 */
	CHECK(!lp_clean_text("\xc2\x85", 64));      /* C1 control */
	CHECK(!lp_clean_text("abcd", 3));

	/* Overall: local disks summed, USB left out unless it is the system disk. */
	d[0] = disk("/", "/", 100, 50, false);
	d[1] = disk("/data", "/data", 300, 288, false);
	d[2] = disk("/media/usb", "/media/usb", 1000, 999, true);
	CHECK(lp_disks_overall(d, 3, &pct, &max, &at) == 0);
	CLOSE_TO(pct, 100.0 * 338 / 400);
	CLOSE_TO(max, 96);
	CHECK(at == 1);
	CHECK(lp_disk_in_overall(&d[0]) && !lp_disk_in_overall(&d[2]));
	d[0].external = true; /* a Raspberry Pi booting from a USB SSD */
	CHECK(lp_disk_in_overall(&d[0]));
	CHECK(lp_disks_overall(d, 1, &pct, &max, &at) == 0 && at == 0);
	CHECK(lp_disks_overall(d + 2, 1, &pct, &max, &at) == -1);
	d[3] = disk("/empty", "/empty", 0, 0, false);
	CHECK(lp_disks_overall(d + 3, 1, &pct, &max, &at) == -1);
	d[0].external = false;

	/* Schema 3: one more column and the fullest disk's path, escaped. */
	samples[0] = sample_at(1791882010000LL, 20);
	samples[1] = sample_at(1791882020000LL, 30);
	samples[1].metrics.ok[LP_M_DISK_MAX] = true;
	samples[1].metrics.value[LP_M_DISK_MAX] = 96.04;
	r.disk_overall = true;
	r.disk_max_path = "/mnt/\"odd\"\\disk";
	CHECK(lp_report_write(&r, (char *)buf, sizeof buf, &len) == 0);
	doc = cJSON_Parse((char *)buf);
	CHECK(doc != NULL);
	if (doc) {
		CHECK(cJSON_GetObjectItem(doc, "schema_version")->valuedouble == 3);
		CHECK(strcmp(cJSON_GetObjectItem(doc, "disk_max_path")->valuestring, "/mnt/\"odd\"\\disk") == 0);
		list = cJSON_GetObjectItem(doc, "samples");
		CHECK(cJSON_GetArraySize(cJSON_GetArrayItem(list, 0)) == 9);
		CHECK(cJSON_IsNull(cJSON_GetArrayItem(cJSON_GetArrayItem(list, 0), 8)));
		CLOSE_TO(cJSON_GetArrayItem(cJSON_GetArrayItem(list, 1), 8)->valuedouble, 96.04);
		cJSON_Delete(doc);
	}
	/* A path the server would refuse is left out; the report still goes. */
	r.disk_max_path = "/bad\npath";
	CHECK(lp_report_write(&r, (char *)buf, sizeof buf, &len) == 0);
	CHECK(strstr((char *)buf, "disk_max_path") == NULL && strstr((char *)buf, "\"schema_version\":3") != NULL);
	/* Not Overall and no fullest-disk reading: schema 2, which every server accepts. */
	r.disk_overall = false;
	r.disk_max_path = "/data";
	samples[1].metrics.ok[LP_M_DISK_MAX] = false;
	CHECK(lp_report_write(&r, (char *)buf, sizeof buf, &len) == 0);
	CHECK(strstr((char *)buf, "\"schema_version\":2") != NULL && strstr((char *)buf, "disk_max_path") == NULL);

	/* Settings: overall, auto, and the fullest-disk threshold. */
	CHECK(parse(CFG2("{\"disk_path\":\"overall\",\"network_interface\":\"overall\"}", "{\"disk_max_percent\":90}"), &c) == LP_CONFIG_OK);
	CHECK(c.disk_overall && c.net_overall && c.disk_path_valid && !c.interface_explicit);
	CHECK(c.has_threshold[LP_M_DISK_MAX] && c.threshold[LP_M_DISK_MAX] == 90 && !c.has_threshold[LP_M_DISK]);
	CHECK(parse(CFG2("{\"network_interface\":\"auto\"}", "{}"), &c) == LP_CONFIG_OK);
	CHECK(!c.net_overall && !c.interface_explicit && !c.disk_overall);

	/* The fullest-disk limit is a percentage: the margin subtracts, it doesn't scale. */
	{
		struct lp_rules rules;
		struct lp_sample s;
		int64_t t = 5000000;
		CHECK(parse(CFG2("{\"disk_path\":\"overall\"}", "{\"disk_max_percent\":90}"), &c) == LP_CONFIG_OK);
		c.recovery_margin = 5;
		memset(&rules, 0, sizeof rules);
		for (int i = 0; i < 4; i++) {
			s = sample_at(t += 10000, 10);
			s.metrics.ok[LP_M_DISK_MAX] = true;
			s.metrics.value[LP_M_DISK_MAX] = 95;
			if (lp_rules_feed(&rules, &c, &s) == LP_RULE_BREACH)
				break;
		}
		CHECK(rules.alerting && rules.cause[LP_M_DISK_MAX]);
		/* 86% is below 90 but above the 85% recovery level: still alerting. */
		for (int i = 0; i < 8; i++) {
			s = sample_at(t += 10000, 10);
			s.metrics.ok[LP_M_DISK_MAX] = true;
			s.metrics.value[LP_M_DISK_MAX] = 86;
			CHECK(lp_rules_feed(&rules, &c, &s) == LP_RULE_NONE);
		}
	}

	/* Inventory JSON. */
	d[3] = disk("/mnt/bad", "/mnt/bad", 10, 1, false);
	snprintf(d[3].label, sizeof d[3].label, "bad\x1b");
	d[4] = disk("D:\\", "D:", 2000, 10, true);
	memset(ad, 0, sizeof ad);
	snprintf(ad[0].name, sizeof ad[0].name, "eth0");
	ad[0].kind = LP_ADAPTER_ETHERNET;
	ad[0].physical = ad[0].up = true;
	snprintf(ad[1].name, sizeof ad[1].name, "overall");
	snprintf(ad[2].name, sizeof ad[2].name, "Wi-Fi 2");
	snprintf(ad[2].label, sizeof ad[2].label, "Intel \"AX201\"");
	ad[2].kind = LP_ADAPTER_WIFI;
	ad[2].physical = true;
	CHECK(lp_inventory_write(d, 5, ad, 3, "eth0", (char *)buf, sizeof buf, &len) == 0);
	CHECK(len == strlen((char *)buf));
	doc = cJSON_Parse((char *)buf);
	CHECK(doc != NULL);
	if (doc) {
		CHECK(cJSON_GetObjectItem(doc, "schema_version")->valuedouble == 1);
		CHECK(strcmp(cJSON_GetObjectItem(doc, "default_interface")->valuestring, "eth0") == 0);
		list = cJSON_GetObjectItem(doc, "disks");
		CHECK(cJSON_GetArraySize(list) == 4); /* the bad label is left out */
		item = cJSON_GetArrayItem(list, 3);
		CHECK(strcmp(cJSON_GetObjectItem(item, "path")->valuestring, "D:\\") == 0);
		CHECK(cJSON_IsTrue(cJSON_GetObjectItem(item, "external")) && cJSON_IsFalse(cJSON_GetObjectItem(item, "overall")));
		CHECK(cJSON_GetObjectItem(cJSON_GetArrayItem(list, 1), "total")->valuedouble == 300);
		list = cJSON_GetObjectItem(doc, "adapters");
		CHECK(cJSON_GetArraySize(list) == 2); /* an adapter named overall is left out */
		item = cJSON_GetArrayItem(list, 1);
		CHECK(strcmp(cJSON_GetObjectItem(item, "kind")->valuestring, "wifi") == 0);
		CHECK(strcmp(cJSON_GetObjectItem(item, "label")->valuestring, "Intel \"AX201\"") == 0);
		cJSON_Delete(doc);
	}
	/* Too many long paths: it stops in time and stays valid JSON. */
	for (int i = 0; i < LP_MAX_DISKS; i++) {
		char path[LP_DISK_PATH_SIZE];
		memset(path, 'x', 250);
		path[0] = '/';
		snprintf(path + 250, sizeof path - 250, "%02u", (unsigned)i % 100u);
		many[i] = disk(path, path, 1, 1, false);
	}
	CHECK(lp_inventory_write(many, LP_MAX_DISKS, ad, 3, "", (char *)buf, sizeof buf, &len) == 0);
	CHECK(len <= LP_INVENTORY_MAX_BYTES);
	doc = cJSON_Parse((char *)buf);
	CHECK(doc != NULL);
	if (doc) {
		int n = cJSON_GetArraySize(cJSON_GetObjectItem(doc, "disks"));
		CHECK(n > 5 && n < LP_MAX_DISKS);
		CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(doc, "adapters")) == 2);
		cJSON_Delete(doc);
	}
	/* Whatever length the disks end at, the adapter list still fits (it used to fail
	 * whole when the last disk ended just short of the limit). */
	for (int extra = 0; extra < 64; extra++) {
		bool ok = true;
		for (int i = 0; i < LP_MAX_DISKS; i++) {
			char path[LP_DISK_PATH_SIZE];
			memset(path, 'y', 180 + extra);
			path[0] = '/';
			snprintf(path + 180 + extra, sizeof path - 180 - extra, "%02d", i);
			many[i] = disk(path, path, 1, 1, false);
		}
		ok = lp_inventory_write(many, LP_MAX_DISKS, ad, 3, "", (char *)buf, sizeof buf, &len) == 0;
		doc = ok ? cJSON_Parse((char *)buf) : NULL;
		ok = ok && doc && cJSON_GetArraySize(cJSON_GetObjectItem(doc, "adapters")) == 2;
		cJSON_Delete(doc);
		CHECK(ok);
	}
	/* An adapter named auto would read as Automatic: left out like overall. */
	snprintf(ad[1].name, sizeof ad[1].name, "auto");
	CHECK(lp_adapter_name_reserved("auto") && lp_adapter_name_reserved("overall") && !lp_adapter_name_reserved("eth0"));
	CHECK(lp_inventory_write(d, 5, ad, 3, "eth0", (char *)buf, sizeof buf, &len) == 0);
	CHECK(strstr((char *)buf, "\"auto\"") == NULL && strstr((char *)buf, "\"Wi-Fi 2\"") != NULL);
	CHECK(lp_inventory_write(d, 3, ad, 3, "", (char *)buf, 100, &len) == -1);
}

int main(void)
{
#ifdef _WIN32
	char dir[MAX_PATH];
	DWORD n = GetTempPathA(sizeof dir, dir);

	if (n == 0 || n > sizeof dir - 32)
		return 2;
	snprintf(dir + n, sizeof dir - n, "lp-unit-%lu-%lu", (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());
	if (_mkdir(dir) != 0)
		return 2;
#else
	char dir[] = "/tmp/lp-unit-XXXXXX";

	if (!mkdtemp(dir))
		return 2;
	chmod(dir, 0700);
#endif
	test_cpu();
	test_memory();
	test_network();
	test_disk();
	test_platform();
	test_config();
	test_report();
	test_rules();
	test_options();
	test_api_key(dir);
	test_state(dir);
	test_policy();
	test_mounts();
	test_merge_mounts();
	test_overall();
	test_picker();
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
