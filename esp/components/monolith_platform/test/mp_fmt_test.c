/*
 * mp_fmt.c on a host: the platform's `make test`. The URL rule, base64, the chunking of a
 * certificate into fields, dates, the OTA property's words, and the shape of
 * what the platform registers.
 */
#include <stdio.h>
#include <string.h>

#include "mp_fmt.h"

static int checks, fails;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) { fails++; printf("FAIL  %s:%d  ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
    } while (0)

static void
urls(void)
{
    CHECK(mp_url_ok("http://192.168.0.10:8000/ukaz.bin"), "lan address and port");
    CHECK(mp_url_ok("http://build.lan/ukaz.bin"), "a name");
    CHECK(mp_url_ok("http://[fe80::1]:80/a?b=c#d"), "ipv6 literal, query, fragment");
    CHECK(mp_url_ok("http://a"), "shortest host");
    CHECK(!mp_url_ok(NULL), "null");
    CHECK(!mp_url_ok(""), "empty");
    CHECK(!mp_url_ok("http://"), "no host");
    CHECK(!mp_url_ok("http:///x"), "empty host");
    CHECK(!mp_url_ok("https://192.168.0.10/ukaz.bin"), "https is refused");
    CHECK(!mp_url_ok("HTTP://192.168.0.10/x"), "the scheme is lower case");
    CHECK(!mp_url_ok("ftp://192.168.0.10/x"), "other schemes");
    CHECK(!mp_url_ok("192.168.0.10/x"), "no scheme");
    CHECK(!mp_url_ok("http://user:pw@host/x"), "userinfo");
    CHECK(!mp_url_ok("http://host name/x"), "a space");
    CHECK(!mp_url_ok("http://host/x\ny"), "a control");
    CHECK(!mp_url_ok("http://host/\xc3\xa9"), "non-ASCII");
    CHECK(!mp_url_ok("http://-host/x"), "a host that opens with a dash");
    CHECK(!mp_url_ok("http://host/a\"b"), "a quote");

    char big[MP_URL_MAX + 8];
    memset(big, 'a', sizeof(big));
    memcpy(big, "http://", 7);
    big[MP_URL_MAX] = '\0';
    CHECK(mp_url_ok(big), "exactly the maximum");
    big[MP_URL_MAX] = 'a';
    big[MP_URL_MAX + 1] = '\0';
    CHECK(!mp_url_ok(big), "one over the maximum");
}

static void
b64(void)
{
    static const struct { const char *raw; size_t n; const char *enc; } v[] =
    {
        { "", 0, "" }, { "f", 1, "Zg==" }, { "fo", 2, "Zm8=" }, { "foo", 3, "Zm9v" },
        { "foob", 4, "Zm9vYg==" }, { "fooba", 5, "Zm9vYmE=" }, { "foobar", 6, "Zm9vYmFy" },
    };
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++)
    {
        char e[32];
        uint8_t d[32];
        CHECK(mp_b64_encode(e, sizeof(e), (const uint8_t *)v[i].raw, v[i].n) == (int)strlen(v[i].enc) &&
              !strcmp(e, v[i].enc), "encode %zu", v[i].n);
        if (v[i].n)
        {
            int n = mp_b64_decode(d, sizeof(d), v[i].enc, strlen(v[i].enc));
            CHECK(n == (int)v[i].n && !memcmp(d, v[i].raw, v[i].n), "decode %zu", v[i].n);
        }
    }

    /* All byte values survive, and the two odd characters of the alphabet. */
    uint8_t all[256], back[256];
    char e[400];
    for (int i = 0; i < 256; i++) { all[i] = (uint8_t)i; }
    int el = mp_b64_encode(e, sizeof(e), all, sizeof(all));
    CHECK(el == 344, "256 bytes encode to 344 characters, got %d", el);
    CHECK(mp_b64_decode(back, sizeof(back), e, (size_t)el) == 256 && !memcmp(all, back, 256), "round trip");
    CHECK(strchr(e, '+') && strchr(e, '/'), "uses + and /");

    uint8_t d[8];
    CHECK(mp_b64_decode(d, sizeof(d), "Zm9", 3) == -1, "not a multiple of four");
    CHECK(mp_b64_decode(d, sizeof(d), "Zm9v!A==", 8) == -1, "a bad character");
    CHECK(mp_b64_decode(d, sizeof(d), "Zg==Zg==", 8) == -1, "padding in the middle");
    CHECK(mp_b64_decode(d, sizeof(d), "Z===", 4) == -1, "three pads");
    CHECK(mp_b64_decode(d, sizeof(d), "Zg=A", 4) == -1, "pad then data");
    CHECK(mp_b64_decode(d, sizeof(d), "Zm9vYmFy", 8) == 6, "fits exactly");
    CHECK(mp_b64_decode(d, 5, "Zm9vYmFy", 8) == -1, "does not fit");
    CHECK(mp_b64_decode(d, sizeof(d), "", 0) == -1, "empty is refused");
    CHECK(mp_b64_encode(e, 4, (const uint8_t *)"foo", 3) == -1, "no room for the NUL");
    CHECK(mp_b64_encode(e, 5, (const uint8_t *)"foo", 3) == 4, "room for the NUL");
}

static void
chunks(void)
{
    char out[64];
    CHECK(mp_chunk(out, sizeof(out), "abcdefghij", 10, 4) == 12 && !strcmp(out, "abcd:efgh:ij"), "chunk by four");
    CHECK(mp_chunk(out, sizeof(out), "abcd", 4, 4) == 4 && !strcmp(out, "abcd"), "exactly one chunk");
    CHECK(mp_chunk(out, sizeof(out), "", 0, 4) == 0 && !*out, "nothing");
    CHECK(mp_chunk(out, 5, "abcdef", 6, 4) == -1, "too small");
    CHECK(mp_chunk(out, 11, "abcdefghij", 10, 4) == -1, "a separator does not fit");
    CHECK(mp_chunk(out, sizeof(out), "abc", 3, 0) == -1, "zero chunk");

    char s[] = "abcd:efgh:ij";
    mp_unchunk(s);
    CHECK(!strcmp(s, "abcdefghij"), "unchunk");

    /* 600 characters in 240s: 3 fields, none over the field limit. */
    char long_in[601], long_out[700];
    memset(long_in, 'A', 600); long_in[600] = '\0';
    int n = mp_chunk(long_out, sizeof(long_out), long_in, 600, 240);
    CHECK(n == 602, "two separators");
    int fields = 1, run = 0, widest = 0;
    for (int i = 0; i < n; i++)
    {
        if (long_out[i] == ':') { fields++; run = 0; } else if (++run > widest) { widest = run; }
    }
    CHECK(fields == 3 && widest == 240, "3 fields of 240 at most (%d, %d)", fields, widest);
    mp_unchunk(long_out);
    CHECK(!strcmp(long_out, long_in), "and back");
}

static void
dates(void)
{
    char d[16];
    CHECK(mp_fmt_date(d, sizeof(d), 2027, 3, 9) == 8 && !strcmp(d, "2027.3.9"), "not padded");
    CHECK(mp_fmt_date(d, sizeof(d), 2026, 12, 31) == 10 && !strcmp(d, "2026.12.31"), "two digits");
    CHECK(mp_fmt_date(d, sizeof(d), 2026, 13, 1) == -1, "month 13");
    CHECK(mp_fmt_date(d, sizeof(d), 2026, 0, 1) == -1, "month 0");
    CHECK(mp_fmt_date(d, sizeof(d), 2026, 1, 32) == -1, "day 32");
    CHECK(mp_fmt_date(d, sizeof(d), 0, 1, 1) == -1, "year 0");
    CHECK(mp_fmt_date(d, 8, 2027, 3, 9) == -1, "no room");
    CHECK(!strchr("2027.3.9", ':') && !strchr("2027.3.9", '-'), "no separators the wire cannot carry");
}

static void
versions(void)
{
    CHECK(mp_ver_cmp("0.2.0", "0.2.0") == 0, "equal");
    CHECK(mp_ver_cmp("0.1.9", "0.2.0") == -1, "older");
    CHECK(mp_ver_cmp("0.3.0", "0.2.9") == 1, "newer");
    CHECK(mp_ver_cmp("0.10.0", "0.9.0") == 1, "numeric, not text");
    CHECK(mp_ver_cmp("1.0", "1.0.0") == 0, "a missing part is 0");
    CHECK(mp_ver_cmp("1.0", "1.0.1") == -1, "a missing part is 0, older");
    CHECK(mp_ver_cmp("2", "1.9.9") == 1, "one part");
    CHECK(mp_ver_cmp("0.2.0-3-gabc123", "0.2.0") == 0, "a suffix is ignored");
    CHECK(mp_ver_cmp("0.2.1-dirty", "0.2.0") == 1, "a suffix is ignored, newer");
    CHECK(mp_ver_cmp("dev", "0.2.0") == MP_VER_BAD, "no number");
    CHECK(mp_ver_cmp("", "0.2.0") == MP_VER_BAD, "empty");
    CHECK(mp_ver_cmp("0.2.0", NULL) == MP_VER_BAD, "null");
    CHECK(mp_ver_cmp("1..2", "1.0.2") == MP_VER_BAD, "an empty part");
    CHECK(mp_ver_cmp("1.", "1.0") == MP_VER_BAD, "a trailing dot");
    CHECK(mp_ver_cmp("99999999999", "1") == MP_VER_BAD, "too large");
    CHECK(mp_ver_cmp("1.2.3.4.5.6.7.8.9", "1") == MP_VER_BAD, "too many parts");
}

static void
ota(void)
{
    char s[40];
    CHECK(mp_ota_fmt(s, sizeof(s), MP_OTA_IDLE, 0, NULL) == 4 && !strcmp(s, "IDLE"), "idle");
    mp_ota_fmt(s, sizeof(s), MP_OTA_DOWNLOADING, 45, NULL);
    CHECK(!strcmp(s, "DOWNLOADING.45"), "downloading");
    mp_ota_fmt(s, sizeof(s), MP_OTA_DOWNLOADING, 130, NULL);
    CHECK(!strcmp(s, "DOWNLOADING.100"), "clamped high");
    mp_ota_fmt(s, sizeof(s), MP_OTA_DOWNLOADING, -3, NULL);
    CHECK(!strcmp(s, "DOWNLOADING.0"), "clamped low");
    mp_ota_fmt(s, sizeof(s), MP_OTA_VERIFYING, 0, NULL);
    CHECK(!strcmp(s, "VERIFYING"), "verifying");
    mp_ota_fmt(s, sizeof(s), MP_OTA_REBOOTING, 0, NULL);
    CHECK(!strcmp(s, "REBOOTING"), "rebooting");
    mp_ota_fmt(s, sizeof(s), MP_OTA_FAILED, 0, "SIGNATURE");
    CHECK(!strcmp(s, "FAILED.SIGNATURE"), "failed");
    mp_ota_fmt(s, sizeof(s), MP_OTA_FAILED, 0, "bad:reason");
    CHECK(!strcmp(s, "FAILED.UNKNOWN"), "a reason that is not a token");
    mp_ota_fmt(s, sizeof(s), MP_OTA_FAILED, 0, NULL);
    CHECK(!strcmp(s, "FAILED.UNKNOWN"), "no reason");
    CHECK(mp_ota_fmt(s, 6, MP_OTA_VERIFYING, 0, NULL) == -1, "no room");

    int last = 0;
    CHECK(!mp_ota_progress_due(&last, 0), "nothing yet");
    CHECK(!mp_ota_progress_due(&last, 4), "4 is not five");
    CHECK(mp_ota_progress_due(&last, 5) && last == 5, "5");
    CHECK(!mp_ota_progress_due(&last, 9), "9");
    CHECK(mp_ota_progress_due(&last, 12) && last == 12, "a jump");
    CHECK(mp_ota_progress_due(&last, 99) && last == 99, "99");
    CHECK(mp_ota_progress_due(&last, 100) && last == 100, "100 closes it");
    CHECK(!mp_ota_progress_due(&last, 100), "but once");
    int pubs = 0;
    last = 0;
    for (int p = 0; p <= 100; p++) { if (mp_ota_progress_due(&last, p)) { pubs++; } }
    CHECK(pubs == 20, "a slow download is 20 publishes, got %d", pubs);
}

static void
projects(void)
{
    CHECK(mp_project_ok("ukaz", "ukaz"), "the same board");
    CHECK(!mp_project_ok("ukaz", "fulgur"), "another board's image");
    CHECK(!mp_project_ok("ukaz", "ukaz2"), "a longer name");
    CHECK(!mp_project_ok("ukaz", "uka"), "a prefix");
    CHECK(!mp_project_ok("ukaz", "Ukaz"), "case counts");
    CHECK(!mp_project_ok("ukaz", ""), "empty incoming");
    CHECK(!mp_project_ok("", ""), "both empty");
    CHECK(!mp_project_ok(NULL, "ukaz"), "null running");
    CHECK(!mp_project_ok("ukaz", NULL), "null incoming");

    /* esp_app_desc_t.project_name is 32 bytes; a full one has no NUL. */
    char full[MP_PROJECT_NAME_MAX], full2[MP_PROJECT_NAME_MAX];
    memset(full, 'a', sizeof(full));
    memset(full2, 'a', sizeof(full2));
    CHECK(!mp_project_ok(full, full2), "unterminated names are refused");
    full[MP_PROJECT_NAME_MAX - 1] = '\0';
    full2[MP_PROJECT_NAME_MAX - 1] = '\0';
    CHECK(mp_project_ok(full, full2), "31 characters and a NUL are fine");
    full2[MP_PROJECT_NAME_MAX - 2] = 'b';
    CHECK(!mp_project_ok(full, full2), "differing in the last character");
}

static void
refusals(void)
{
    CHECK(mp_refusal_counts(true, 0), "a fatal TLS alert counts");
    CHECK(mp_refusal_counts(false, 403), "HTTP 403 counts");
    CHECK(mp_refusal_counts(true, 403), "both count");
    CHECK(!mp_refusal_counts(false, 409), "409, the node's old connection, does not");
    CHECK(!mp_refusal_counts(false, 429), "429 does not");
    CHECK(!mp_refusal_counts(false, 503), "503 does not");
    CHECK(!mp_refusal_counts(false, 101), "a connection made does not");
    CHECK(!mp_refusal_counts(false, 0), "no answer (hub or WiFi down) does not");
    CHECK(!mp_refusal_counts(false, -1), "an answer that is no HTTP does not");
    CHECK(!mp_refusal_counts(false, 404), "other statuses do not");

    CHECK(mp_ota_version_refusal(1) == NULL, "newer may be installed");
    CHECK(strcmp(mp_ota_version_refusal(0), "SAME_VERSION") == 0, "equal is refused");
    CHECK(strcmp(mp_ota_version_refusal(-1), "DOWNGRADE") == 0, "older is refused");
    CHECK(strcmp(mp_ota_version_refusal(MP_VER_BAD), "VERSION") == 0, "unreadable is refused");
    CHECK(mp_ota_version_refusal(mp_ver_cmp("0.2.1", "0.2.0")) == NULL, "0.2.1 over 0.2.0");
    CHECK(mp_ota_version_refusal(mp_ver_cmp("0.2.0-3-gabc", "0.2.0")) != NULL, "a suffix is no newer");
}

static void
wifi_conf(void)
{
    mp_wifi_net_t n[2];
    CHECK(mp_wifi_conf_parse("ssid1=home\npass1=s3cret=x y\nssid2=\npass2=\n", n) == 1, "one network");
    CHECK(!strcmp(n[0].ssid, "home") && !strcmp(n[0].pass, "s3cret=x y"), "value is the rest of the line");
    CHECK(mp_wifi_conf_parse("ssid1=a\r\npass1=b\r\nssid2=c\r\npass2=d\r\n", n) == 2, "two networks, CRLF");
    CHECK(!strcmp(n[1].ssid, "c") && !strcmp(n[1].pass, "d") && !strcmp(n[0].pass, "b"), "both read");
    CHECK(mp_wifi_conf_parse("ssid1=a\npass1=\nunknown=zz\nnonsense\nssid2=b", n) == 2, "open network, unknown skipped, no final newline");
    CHECK(mp_wifi_conf_parse("pass1=b\nssid2=c\n", n) == -1, "no first SSID");
    CHECK(mp_wifi_conf_parse("ssid1=\npass1=b\n", n) == -1, "empty first SSID");
    CHECK(mp_wifi_conf_parse("", n) == -1, "empty file");
    CHECK(mp_wifi_conf_parse(NULL, n) == -1, "null");
    char big[200];
    snprintf(big, sizeof(big), "ssid1=%033d\n", 0);
    CHECK(mp_wifi_conf_parse(big, n) == -1, "an SSID of 33 bytes");
    snprintf(big, sizeof(big), "ssid1=%032d\n", 0);
    CHECK(mp_wifi_conf_parse(big, n) == 1, "an SSID of 32 bytes");
    snprintf(big, sizeof(big), "ssid1=a\npass1=%065d\n", 0);
    CHECK(mp_wifi_conf_parse(big, n) == -1, "a password of 65 bytes");
    snprintf(big, sizeof(big), "ssid1=a\npass1=%064d\n", 0);
    CHECK(mp_wifi_conf_parse(big, n) == 1, "a password of 64 bytes");
}

static void
registered(void)
{
    static const char *const l[] =
    {
        MP_REG_PROP_OTA, MP_REG_PROP_CERT_UNTIL, MP_REG_PROP_WIFI_RSSI,
        MP_REG_ACT_OTA, MP_REG_ACT_CSR, MP_REG_ACT_CERT,
        MP_REG_PROP_UPTIME("board"), MP_REG_PROP_VERSION,
    };
    for (size_t i = 0; i < sizeof(l) / sizeof(l[0]); i++)
    {
        int colons = 0;
        for (const char *p = l[i]; *p; p++) { if (*p == ':') { colons++; } }
        if (!strncmp(l[i], "REG:PROP:", 9)) { CHECK(colons == 2 + 5 - 1, "prop fields in %s", l[i]); }
        else if (!strncmp(l[i], "REG:ACT:", 8)) { CHECK(colons == 2 + 4 - 1, "act fields in %s", l[i]); }
        else { CHECK(0, "neither a prop nor an act: %s", l[i]); }
        CHECK(!strchr(l[i], '%') && strlen(l[i]) < 160, "fits and needs no escaping: %s", l[i]);
    }
    CHECK(!strncmp(MP_REG_PROP_OTA, "REG:PROP:OTA:str::r:", 20), "OTA is a read-only str");
    CHECK(!strncmp(MP_REG_PROP_CERT_UNTIL, "REG:PROP:CERT.UNTIL:str::r:", 27), "CERT.UNTIL is a read-only str");
    CHECK(!strncmp(MP_REG_PROP_WIFI_RSSI, "REG:PROP:WIFI.RSSI:int:-127|0:r:", 32), "WIFI.RSSI is a read-only int, -127 to 0");
    CHECK(!strcmp(MP_REG_PROP_UPTIME("ukaz"), "REG:PROP:UPTIME:dur::r:time since ukaz started"), "UPTIME, as every board has registered it");
}

int
main(void)
{
    urls();
    b64();
    chunks();
    dates();
    versions();
    ota();
    projects();
    registered();
    refusals();
    wifi_conf();
    printf("mp_fmt: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
