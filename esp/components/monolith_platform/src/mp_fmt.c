#include "mp_fmt.h"

#include <stdio.h>
#include <string.h>

/* ---- URL --------------------------------------------------------------- */

bool
mp_url_ok(const char *url)
{
    static const char scheme[] = "http://";
    if (!url) { return false; }
    size_t len = strnlen(url, MP_URL_MAX + 1);
    if (len > MP_URL_MAX || len <= sizeof(scheme) - 1) { return false; }
    if (strncmp(url, scheme, sizeof(scheme) - 1) != 0) { return false; }

    for (size_t i = 0; i < len; i++)
    {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7F || c == '"' || c == '\\' || c == '<' || c == '>' ||
            c == '^' || c == '`' || c == '{' || c == '|' || c == '}')
        { return false; }
    }

    /* The authority: up to the first '/', '?' or '#'. */
    const char *a = url + sizeof(scheme) - 1;
    size_t n = strcspn(a, "/?#");
    if (n == 0) { return false; }
    for (size_t i = 0; i < n; i++)
    {
        char c = a[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  c == '.' || c == '-' || c == ':' || c == '[' || c == ']';
        if (!ok) { return false; }
    }
    /* Not just punctuation: it must begin with a letter, a digit or '['. */
    char f = a[0];
    return (f >= '0' && f <= '9') || (f >= 'a' && f <= 'z') || (f >= 'A' && f <= 'Z') || f == '[';
}

/* ---- base64 ------------------------------------------------------------ */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int
mp_b64_encode(char *dst, size_t cap, const uint8_t *src, size_t n)
{
    size_t need = (n + 2) / 3 * 4;
    if (!dst || (!src && n) || cap < need + 1) { return -1; }
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3)
    {
        uint32_t v = (uint32_t)src[i] << 16;
        if (i + 1 < n) { v |= (uint32_t)src[i + 1] << 8; }
        if (i + 2 < n) { v |= src[i + 2]; }
        dst[o++] = B64[(v >> 18) & 63];
        dst[o++] = B64[(v >> 12) & 63];
        dst[o++] = (i + 1 < n) ? B64[(v >> 6) & 63] : '=';
        dst[o++] = (i + 2 < n) ? B64[v & 63] : '=';
    }
    dst[o] = '\0';
    return (int)o;
}

static int
b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') { return c - 'A'; }
    if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
    if (c >= '0' && c <= '9') { return c - '0' + 52; }
    if (c == '+') { return 62; }
    if (c == '/') { return 63; }
    return -1;
}

int
mp_b64_decode(uint8_t *dst, size_t cap, const char *src, size_t n)
{
    if (!dst || !src || n == 0 || n % 4 != 0) { return -1; }
    size_t pad = 0;
    if (src[n - 1] == '=') { pad++; }
    if (src[n - 2] == '=') { pad++; }
    size_t out = n / 4 * 3 - pad;
    if (out > cap) { return -1; }

    size_t o = 0;
    for (size_t i = 0; i < n; i += 4)
    {
        const bool last = (i + 4 == n);
        int v[4];
        for (int k = 0; k < 4; k++)
        {
            char c = src[i + k];
            if (c == '=')
            {
                /* Padding only in the last quantum's last one or two places. */
                if (!last || k < 2 || (k == 2 && src[i + 3] != '=')) { return -1; }
                v[k] = 0;
            }
            else if ((v[k] = b64_val(c)) < 0) { return -1; }
        }
        uint32_t w = (uint32_t)v[0] << 18 | (uint32_t)v[1] << 12 | (uint32_t)v[2] << 6 | (uint32_t)v[3];
        if (o < out) { dst[o++] = (uint8_t)(w >> 16); }
        if (o < out) { dst[o++] = (uint8_t)(w >> 8); }
        if (o < out) { dst[o++] = (uint8_t)w; }
    }
    return (int)out;
}

int
mp_chunk(char *dst, size_t cap, const char *src, size_t n, size_t per)
{
    if (!dst || !src || per == 0) { return -1; }
    size_t o = 0;
    for (size_t i = 0; i < n; i++)
    {
        if (i != 0 && i % per == 0)
        {
            if (o + 1 >= cap) { return -1; }
            dst[o++] = ':';
        }
        if (o + 1 >= cap) { return -1; }
        dst[o++] = src[i];
    }
    if (o >= cap) { return -1; }
    dst[o] = '\0';
    return (int)o;
}

void
mp_unchunk(char *s)
{
    char *w = s;
    for (const char *r = s; *r; r++)
    { if (*r != ':') { *w++ = *r; } }
    *w = '\0';
}

/* ---- dates ------------------------------------------------------------- */

int
mp_fmt_date(char *dst, size_t cap, int year, int mon, int day)
{
    if (!dst || year < 1 || year > 9999 || mon < 1 || mon > 12 || day < 1 || day > 31) { return -1; }
    int n = snprintf(dst, cap, "%d.%d.%d", year, mon, day);
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

/* ---- versions ---------------------------------------------------------- */

#define VER_PARTS 8

/* The numeric prefix of v into parts[]; the count, or -1 if it is not one. */
static int
ver_parse(const char *v, unsigned long parts[VER_PARTS])
{
    if (!v) { return -1; }
    int n = 0;
    const char *p = v;
    for (;;)
    {
        if (*p < '0' || *p > '9') { return -1; }
        unsigned long x = 0;
        while (*p >= '0' && *p <= '9')
        {
            x = x * 10 + (unsigned long)(*p - '0');
            if (x > 1000000UL) { return -1; }
            p++;
        }
        if (n == VER_PARTS) { return -1; }
        parts[n++] = x;
        if (*p != '.') { break; }
        p++;                        /* a '.' must be followed by a number */
    }
    return n;
}

int
mp_ver_cmp(const char *a, const char *b)
{
    unsigned long pa[VER_PARTS] = { 0 }, pb[VER_PARTS] = { 0 };
    int na = ver_parse(a, pa), nb = ver_parse(b, pb);
    if (na < 0 || nb < 0) { return MP_VER_BAD; }
    for (int i = 0; i < VER_PARTS; i++)
    {
        if (pa[i] != pb[i]) { return pa[i] < pb[i] ? -1 : 1; }
    }
    return 0;
}

/* ---- project ----------------------------------------------------------- */

bool
mp_project_ok(const char *running, const char *incoming)
{
    if (!running || !incoming) { return false; }
    size_t a = strnlen(running, MP_PROJECT_NAME_MAX);
    size_t b = strnlen(incoming, MP_PROJECT_NAME_MAX);
    if (a == 0 || a >= MP_PROJECT_NAME_MAX) { return false; }
    if (b == 0 || b >= MP_PROJECT_NAME_MAX) { return false; }
    return a == b && memcmp(running, incoming, a) == 0;
}

/* ---- OTA --------------------------------------------------------------- */

int
mp_ota_fmt(char *dst, size_t cap, mp_ota_state_t st, int pct, const char *reason)
{
    if (!dst || cap == 0) { return -1; }
    int n;
    switch (st)
    {
        case MP_OTA_IDLE:        n = snprintf(dst, cap, "IDLE"); break;
        case MP_OTA_DOWNLOADING:
            n = snprintf(dst, cap, "DOWNLOADING.%d", pct < 0 ? 0 : pct > 100 ? 100 : pct);
            break;
        case MP_OTA_VERIFYING:   n = snprintf(dst, cap, "VERIFYING"); break;
        case MP_OTA_REBOOTING:   n = snprintf(dst, cap, "REBOOTING"); break;
        case MP_OTA_FAILED:
        {
            bool ok = reason && *reason;
            for (const char *p = reason; ok && *p; p++)
            { ok = (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_'; }
            n = snprintf(dst, cap, "FAILED.%s", ok ? reason : "UNKNOWN");
            break;
        }
        default: return -1;
    }
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

int
mp_wifi_conf_parse(const char *text, mp_wifi_net_t out[2])
{
    if (!text || !out) { return -1; }
    memset(out, 0, 2 * sizeof(out[0]));

    for (const char *p = text; *p; )
    {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        const char *next = eol ? eol + 1 : p + len;
        if (len > 0 && p[len - 1] == '\r') { len--; }

        const char *eq = memchr(p, '=', len);
        if (eq)
        {
            size_t klen = (size_t)(eq - p), vlen = len - klen - 1;
            const char *v = eq + 1;
            char *dst = NULL;
            size_t cap = 0;
            if      (klen == 5 && !memcmp(p, "ssid1", 5)) { dst = out[0].ssid; cap = MP_WIFI_SSID_MAX; }
            else if (klen == 5 && !memcmp(p, "pass1", 5)) { dst = out[0].pass; cap = MP_WIFI_PASS_MAX; }
            else if (klen == 5 && !memcmp(p, "ssid2", 5)) { dst = out[1].ssid; cap = MP_WIFI_SSID_MAX; }
            else if (klen == 5 && !memcmp(p, "pass2", 5)) { dst = out[1].pass; cap = MP_WIFI_PASS_MAX; }
            if (dst)
            {
                if (vlen > cap) { memset(out, 0, 2 * sizeof(out[0])); return -1; }
                memcpy(dst, v, vlen);
                dst[vlen] = '\0';
            }
        }
        p = next;
    }
    if (!out[0].ssid[0]) { return -1; }
    return out[1].ssid[0] ? 2 : 1;
}

const char *
mp_ota_version_refusal(int vc)
{
    if (vc == MP_VER_BAD) { return "VERSION"; }
    if (vc < 0)  { return "DOWNGRADE"; }
    if (vc == 0) { return "SAME_VERSION"; }
    return NULL;
}

bool
mp_refusal_counts(bool tls_fatal_alert, int http_status)
{
    return tls_fatal_alert || http_status == 403;
}

bool
mp_ota_progress_due(int *last, int pct)
{
    if (!last) { return false; }
    if (pct > 100) { pct = 100; }
    if (pct >= *last + 5 || (pct == 100 && *last < 100))
    { *last = pct; return true; }
    return false;
}
