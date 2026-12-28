/* data_import.c — legacy admin/cloud data migration HTTP endpoints.
 *
 * POST /api/session/import  raw Format,3 CSV body + metadata query params
 * POST /api/log/import      legacy summary-only log (query metadata + binary trace)
 *
 * Both endpoints are idempotent: sessions by session_uuid (+ source hash),
 * legacy logs by source hash. No fake samples are created for legacy logs. */
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "race_store.h"
#include "tstore.h"
#include "log_store.h"
#include "rb_uuid.h"
#include "config.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <ctype.h>
#include <math.h>

static const char *TAG = "dataimport";

#define IMPORT_MAX_CSV_BYTES (2 * 1024 * 1024)
#define IMPORT_MAX_ROWS      60000

/* ---------------- query/body helpers ---------------- */
static void url_decode(char *s) {
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '+') *o++ = ' ';
        else if (*p == '%' && isxdigit((unsigned char)p[1]) &&
                 isxdigit((unsigned char)p[2])) {
            int hi = isdigit((unsigned char)p[1]) ? p[1] - '0'
                                                  : (tolower((unsigned char)p[1]) - 'a' + 10);
            int lo = isdigit((unsigned char)p[2]) ? p[2] - '0'
                                                  : (tolower((unsigned char)p[2]) - 'a' + 10);
            *o++ = (char)((hi << 4) | lo);
            p += 2;
        } else {
            *o++ = *p;
        }
    }
    *o = 0;
}

static bool q_str(httpd_req_t *req, const char *key, char *out, int cap) {
    if (!out || cap <= 0) return false;
    out[0] = 0;
    char q[2048];
    char v[1024];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) return false;
    if (httpd_query_key_value(q, key, v, sizeof(v)) != ESP_OK) return false;
    url_decode(v);
    snprintf(out, (size_t)cap, "%s", v);
    return true;
}

static int q_int(httpd_req_t *req, const char *key, int defv) {
    char v[48];
    if (!q_str(req, key, v, sizeof(v)) || !v[0]) return defv;
    return atoi(v);
}

static double q_double(httpd_req_t *req, const char *key, double defv) {
    char v[64];
    if (!q_str(req, key, v, sizeof(v)) || !v[0]) return defv;
    return strtod(v, NULL);
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Empty string -> all-zero hash (allowed). Non-empty must be 64 hex digits. */
static bool parse_hash32(const char *s, uint8_t out[32]) {
    memset(out, 0, 32);
    if (!s || !s[0]) return true;
    if (strlen(s) != 64) return false;
    for (int i = 0; i < 32; i++) {
        int hi = hex_nibble(s[i * 2]);
        int lo = hex_nibble(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static void drain_body(httpd_req_t *req) {
    int rem = req->content_len;
    char tmp[512];
    int tmo = 0;
    while (rem > 0) {
        int want = rem > (int)sizeof(tmp) ? (int)sizeof(tmp) : rem;
        int r = httpd_req_recv(req, tmp, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++tmo > 50) break;
            continue;
        }
        if (r <= 0) break;
        rem -= r;
        tmo = 0;
    }
}

static char *body_read(httpd_req_t *req, int max_len, int *out_len) {
    if (out_len) *out_len = 0;
    int len = req->content_len;
    if (len < 0 || len > max_len) return NULL;
    char *buf = (char *)heap_caps_malloc((size_t)len + 1,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return NULL;
    int got = 0, tmo = 0;
    while (got < len) {
        int r = httpd_req_recv(req, buf + got, len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++tmo > 100) break;
            continue;
        }
        if (r <= 0) break;
        got += r;
        tmo = 0;
    }
    if (got != len) { free(buf); return NULL; }
    buf[len] = 0;
    if (out_len) *out_len = len;
    return buf;
}

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *body) {
    if (status) httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

/* ---------------- CSV parsing (admin Format,3) ---------------- */
typedef struct {
    uint32_t first_idx, last_idx, count;
    uint32_t first_t, last_t;
} lap_stat_t;

typedef struct {
    double ts;
    double elapsed;
    double lat, lon, speed, acc;
    double glat, glong;
    int frag, lap, sats, fix;
    int fields;
} csv_row_t;

static int parse_csv_row(const char *line, csv_row_t *r) {
    double ts = 0, elapsed = 0, lat = 0, lon = 0, spd = 0, acc = 0;
    double glat = 0, glong = 0;
    int frag = 0, lap = 0, sats = 0, fix = 0;
    int n = sscanf(line,
                   "%lf,%d,%d,%lf,%lf,%lf,%lf,%lf,%d,%d,%lf,%lf",
                   &ts, &frag, &lap, &elapsed, &lat, &lon, &spd, &acc, &sats, &fix,
                   &glat, &glong);
    if (n < 7) return -1;
    if (!isfinite(ts) || !isfinite(elapsed) || !isfinite(lat) || !isfinite(lon) ||
        !isfinite(spd) || !isfinite(acc))
        return -1;
    if (n >= 12 && (!isfinite(glat) || !isfinite(glong))) return -1;
    if (lap < 1 || lap > 65535) return -1;
    if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) return -1;
    if (elapsed < 0.0 || elapsed > 4294967.0) return -1;
    r->ts = ts;
    r->elapsed = elapsed;
    r->lat = lat;
    r->lon = lon;
    r->speed = spd;
    r->acc = (n >= 8) ? acc : -1.0;
    r->frag = frag;
    r->lap = lap;
    r->sats = (n >= 9) ? sats : 0;
    r->fix = (n >= 10) ? fix : 0;
    r->glat = (n >= 12) ? glat : 0.0;
    r->glong = (n >= 12) ? glong : 0.0;
    r->fields = n;
    return 0;
}

typedef struct {
    race_sample_v4_t *samples;
    uint32_t count;
    uint32_t max_lap;
    uint32_t last_t_ms;
    lap_stat_t *stats;
} csv_parsed_t;

static void csv_parsed_free(csv_parsed_t *p) {
    if (!p) return;
    free(p->samples);
    free(p->stats);
    p->samples = NULL;
    p->stats = NULL;
}

/* Two-pass parse: count/validate rows, then materialize samples/lap stats. */
static bool parse_csv_dataset(char *csv, int len, csv_parsed_t *out) {
    memset(out, 0, sizeof(*out));
    if (!csv || len < 8) return false;
    if (strncmp(csv, "Format,3", 8) != 0) return false;

    char linebuf[256];
    uint32_t rows = 0;
    uint32_t max_lap = 0;
    const char *p = csv;
    const char *end = csv + len;
    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        size_t ll = (size_t)(le - p);
        if (ll > 0 && p[ll - 1] == '\r') ll--;
        if (ll > 0 && (isdigit((unsigned char)p[0]) || p[0] == '-')) {
            if (ll >= sizeof(linebuf)) return false;
            memcpy(linebuf, p, ll);
            linebuf[ll] = 0;
            csv_row_t r;
            if (parse_csv_row(linebuf, &r) != 0) return false;
            rows++;
            if ((uint32_t)r.lap > max_lap) max_lap = (uint32_t)r.lap;
            if (rows > IMPORT_MAX_ROWS) return false;
        }
        p = nl ? nl + 1 : end;
    }
    if (rows == 0 || max_lap == 0 || max_lap > 1000) return false;

    out->samples = (race_sample_v4_t *)heap_caps_calloc(
        rows, sizeof(race_sample_v4_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    out->stats = (lap_stat_t *)heap_caps_calloc(
        (size_t)max_lap + 1, sizeof(lap_stat_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out->samples || !out->stats) { csv_parsed_free(out); return false; }

    uint32_t idx = 0;
    p = csv;
    while (p < end) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        size_t ll = (size_t)(le - p);
        if (ll > 0 && p[ll - 1] == '\r') ll--;
        if (ll > 0 && (isdigit((unsigned char)p[0]) || p[0] == '-')) {
            if (ll >= sizeof(linebuf)) { csv_parsed_free(out); return false; }
            memcpy(linebuf, p, ll);
            linebuf[ll] = 0;
            csv_row_t r;
            if (parse_csv_row(linebuf, &r) != 0 || idx >= rows) {
                csv_parsed_free(out);
                return false;
            }
            race_sample_v4_t *sm = &out->samples[idx];
            memset(sm, 0, sizeof(*sm));
            double ms = r.elapsed * 1000.0;
            uint32_t t_ms = (uint32_t)llround(ms);
            double kmh = r.speed * 3.6;
            long s10 = llround(kmh * 10.0);
            if (s10 < 0) s10 = 0;
            if (s10 > 65535) s10 = 65535;
            sm->t_ms = t_ms;
            sm->lat_e7 = (int32_t)llround(r.lat * 1e7);
            sm->lon_e7 = (int32_t)llround(r.lon * 1e7);
            sm->speed10 = (uint16_t)s10;
            if (r.fields >= 8 && r.acc >= 0.0) {
                long ac = llround(r.acc * 100.0);
                if (ac < 0) ac = 0;
                if (ac > 65534) ac = 65534;
                sm->accuracy_cm = (uint16_t)ac;
            } else {
                sm->accuracy_cm = 0xFFFFu;
            }
            sm->lap = (uint16_t)r.lap;
            sm->sats = (uint8_t)(r.sats < 0 ? 0 : (r.sats > 255 ? 255 : r.sats));
            sm->fix_type = (uint8_t)(r.fix < 0 ? 0 : (r.fix > 255 ? 255 : r.fix));
            sm->flags = 1;
            if (r.fields >= 12) {
                long gl = llround(r.glat * 1000.0);
                long gn = llround(r.glong * 1000.0);
                if (gl < -32768) gl = -32768;
                if (gl > 32767) gl = 32767;
                if (gn < -32768) gn = -32768;
                if (gn > 32767) gn = 32767;
                sm->g_lat_mg = (int16_t)gl;
                sm->g_long_mg = (int16_t)gn;
            }
            lap_stat_t *st = &out->stats[r.lap];
            if (st->count == 0) {
                st->first_idx = idx;
                st->first_t = t_ms;
            }
            st->last_idx = idx;
            st->last_t = t_ms;
            st->count++;
            idx++;
        }
        p = nl ? nl + 1 : end;
    }
    if (idx != rows) { csv_parsed_free(out); return false; }
    out->count = rows;
    out->max_lap = max_lap;
    out->last_t_ms = out->samples[rows - 1].t_ms;
    return true;
}

static int parse_lap_times(const char *s, float *out, int cap) {
    if (!s || !s[0]) return 0;
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", s);
    int n = 0;
    char *save = NULL;
    for (char *tok = strtok_r(tmp, ",", &save); tok && n < cap;
         tok = strtok_r(NULL, ",", &save)) {
        out[n++] = (float)strtod(tok, NULL);
    }
    return n;
}

/* ---------------- POST /api/session/import ---------------- */
esp_err_t h_api_session_import(httpd_req_t *req) {
    char su[40], tu[40], trid[40], tn[64], hx[80], lts[1024];
    rb_uuid_t sid, tid, trid_u;
    rb_uuid_clear(&sid);
    rb_uuid_clear(&tid);
    rb_uuid_clear(&trid_u);
    if (!q_str(req, "session_uuid", su, sizeof(su)) || !rb_uuid_parse(su, &sid))
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"session_uuid\"}");
    if (!q_str(req, "track_uuid", tu, sizeof(tu)) || !rb_uuid_parse(tu, &tid))
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"track_uuid\"}");
    bool have_trid = false;
    if (q_str(req, "track_revision_id", trid, sizeof(trid)) && trid[0]) {
        if (!rb_uuid_parse(trid, &trid_u))
            return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"track_revision_id\"}");
        have_trid = true;
    }
    q_str(req, "track_name", tn, sizeof(tn));
    q_str(req, "content_hash", hx, sizeof(hx));
    uint8_t source_hash[32];
    if (!parse_hash32(hx, source_hash))
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"content_hash\"}");
    int start_epoch = q_int(req, "start_epoch", 0);
    int duration_ms = q_int(req, "duration_ms", 0);
    int track_version = q_int(req, "track_version", 0);
    int mode = q_int(req, "mode", 1);
    int vehicle = q_int(req, "vehicle", 0);
    int reverse = q_int(req, "reverse", 0);
    if (start_epoch <= 0)
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"start_epoch\"}");

    /* Idempotency check before pulling the (large) CSV body. */
    int exist_slot = -1;
    race_hdr_t eh;
    if (race_store_find_session(&sid, &exist_slot, &eh)) {
        bool same = (memcmp(eh.source_hash, source_hash, 32) == 0);
        drain_body(req);
        char resp[256];
        if (!same)
            return send_json(req, "409 Conflict", "{\"ok\":0,\"error\":\"version_conflict\",\"code\":\"session_exists\"}");
        snprintf(resp, sizeof(resp),
                 "{\"ok\":1,\"exists\":1,\"slot\":%d,\"samples\":%lu,\"laps\":%lu}",
                 exist_slot, (unsigned long)eh.sample_count,
                 (unsigned long)eh.lap_count);
        return send_json(req, NULL, resp);
    }

    track_t *tr = (track_t *)heap_caps_malloc(sizeof(track_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tr) return send_json(req, "500 Internal Server Error", "{\"ok\":0,\"error\":\"oom\"}");
    int track_slot = tstore_find_slot_by_uuid(&tid, tr);
    if (track_slot < 0) {
        free(tr);
        drain_body(req);
        return send_json(req, "404 Not Found", "{\"ok\":0,\"error\":\"track_not_found\"}");
    }
    if (!tn[0]) snprintf(tn, sizeof(tn), "%s", tr->name);
    if (!have_trid && !rb_uuid_is_zero(&tr->rev_id)) trid_u = tr->rev_id;
    if (track_version <= 0) track_version = (int)tr->revision;

    if (req->content_len <= 0 || req->content_len > IMPORT_MAX_CSV_BYTES) {
        free(tr);
        return send_json(req, "413 Payload Too Large",
                         "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"csv\"}");
    }
    int csv_len = 0;
    char *csv = body_read(req, IMPORT_MAX_CSV_BYTES, &csv_len);
    if (!csv) {
        free(tr);
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"csv\"}");
    }

    csv_parsed_t parsed;
    bool parsed_ok = parse_csv_dataset(csv, csv_len, &parsed);
    free(csv);
    if (!parsed_ok) {
        free(tr);
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"csv\"}");
    }

    float provided[64];
    int nprov = 0;
    q_str(req, "lap_times", lts, sizeof(lts));
    if (lts[0]) nprov = parse_lap_times(lts, provided, 64);

    uint32_t n_laps = parsed.max_lap;
    race_lap_t *laps = (race_lap_t *)heap_caps_calloc(
        n_laps, sizeof(race_lap_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!laps) {
        csv_parsed_free(&parsed);
        free(tr);
        return send_json(req, "500 Internal Server Error", "{\"ok\":0,\"error\":\"oom\"}");
    }
    for (uint32_t i = 0; i < n_laps; i++) {
        race_lap_t *l = &laps[i];
        lap_stat_t *st = &parsed.stats[i + 1];
        float t = 0.0f;
        if ((int)i < nprov && provided[i] > 0.0f) t = provided[i];
        else if (st->count && st->last_t > st->first_t)
            t = (float)(st->last_t - st->first_t) / 1000.0f;
        l->time = t;
        l->samples = st->count;
        l->sample_start = st->first_idx;
        l->sample_end = st->last_idx;
        rb_uuid_new(&l->id);
        l->sector_count = 0;
        l->flags = 0;
    }

    race_hdr_t tpl;
    memset(&tpl, 0, sizeof(tpl));
    tpl.magic = 0x52534334u; /* RSC4 */
    tpl.ver = 4;
    tpl.valid = 0;
    tpl.id = (uint32_t)start_epoch;
    tpl.track_slot = (uint16_t)track_slot;
    tpl.mode = (uint8_t)(mode & 0xFF);
    tpl.sample_size = RACE_SAMPLE_V4_SIZE;
    snprintf(tpl.track_name, sizeof(tpl.track_name), "%s", tn);
    tpl.start_epoch = (uint32_t)start_epoch;
    tpl.duration_ms = (uint32_t)(duration_ms > 0 ? duration_ms : (int)parsed.last_t_ms);
    tpl.sample_count = parsed.count;
    tpl.lap_count = n_laps;
    tpl.end_epoch = (uint32_t)start_epoch + tpl.duration_ms / 1000u;
    tpl.session_type = 1;
    tpl.vehicle = (uint8_t)(vehicle & 0x0F);
    tpl.reverse = reverse ? 1 : 0;
    tpl.session_id = sid;
    tpl.track_id = tid;
    tpl.track_revision_id = trid_u;
    tpl.track_revision = (uint32_t)track_version;
    memcpy(tpl.source_hash, source_hash, 32);
    free(tr);

    int out_slot = -1;
    race_import_result_t r = race_store_import_session_v4(
        &tpl, parsed.samples, parsed.count, laps, n_laps, &out_slot);
    ESP_LOGI(TAG, "session import '%s' rows=%lu laps=%lu -> %d slot=%d",
             tn, (unsigned long)parsed.count, (unsigned long)n_laps,
             (int)r, out_slot);
    free(laps);
    csv_parsed_free(&parsed);

    char resp[320];
    switch (r) {
    case RACE_IMPORT_OK:
        snprintf(resp, sizeof(resp),
                 "{\"ok\":1,\"exists\":0,\"slot\":%d,\"samples\":%lu,\"laps\":%lu,"
                 "\"session_uuid\":\"%s\"}",
                 out_slot, (unsigned long)tpl.sample_count,
                 (unsigned long)tpl.lap_count, su);
        return send_json(req, NULL, resp);
    case RACE_IMPORT_EXISTS:
        snprintf(resp, sizeof(resp),
                 "{\"ok\":1,\"exists\":1,\"slot\":%d,\"samples\":%lu,\"laps\":%lu,"
                 "\"session_uuid\":\"%s\"}",
                 out_slot, (unsigned long)tpl.sample_count,
                 (unsigned long)tpl.lap_count, su);
        return send_json(req, NULL, resp);
    case RACE_IMPORT_CONFLICT:
        return send_json(req, "409 Conflict",
                         "{\"ok\":0,\"error\":\"version_conflict\"}");
    case RACE_IMPORT_FULL:
        return send_json(req, "507 Insufficient Storage",
                         "{\"ok\":0,\"error\":\"storage_full\"}");
    case RACE_IMPORT_BUSY:
        return send_json(req, "409 Conflict",
                         "{\"ok\":0,\"error\":\"race_active\"}");
    case RACE_IMPORT_INVALID:
        return send_json(req, "400 Bad Request",
                         "{\"ok\":0,\"error\":\"invalid_payload\"}");
    case RACE_IMPORT_IO:
    default:
        return send_json(req, "500 Internal Server Error",
                         "{\"ok\":0,\"error\":\"storage_error\"}");
    }
}

/* ---------------- POST /api/log/import ---------------- */
esp_err_t h_api_log_import(httpd_req_t *req) {
    char tn[64], date[32], hx[80], lts[512];
    if (!q_str(req, "track_name", tn, sizeof(tn)) || !tn[0])
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"track_name\"}");
    if (!q_str(req, "date", date, sizeof(date)) || !date[0])
        snprintf(date, sizeof(date), "REC");
    int index = q_int(req, "index", -1);
    int mode = q_int(req, "mode", 1);
    double duration = q_double(req, "duration", 0.0);
    int laps = q_int(req, "laps", 1);
    double best = q_double(req, "best", 0.0);
    int best_index = q_int(req, "best_index", 0);
    int has_best = q_int(req, "has_best", 0);
    int vehicle = q_int(req, "vehicle", 0);
    int npts = q_int(req, "npts", 0);
    if (laps < 1 || laps > 32 || npts < 0 || npts > TRACE_MAX)
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\"}");
    q_str(req, "hash", hx, sizeof(hx));
    uint8_t source_hash[32];
    if (!parse_hash32(hx, source_hash)) {
        drain_body(req);
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"hash\"}");
    }
    q_str(req, "lap_times", lts, sizeof(lts));
    float lap_times[32];
    memset(lap_times, 0, sizeof(lap_times));
    int nlt = parse_lap_times(lts, lap_times, 32);
    if (nlt != laps) {
        drain_body(req);
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"lap_times\"}");
    }

    int expect = npts * (int)sizeof(pt_t);
    if (req->content_len != expect) {
        drain_body(req);
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"trace\"}");
    }
    char *body = NULL;
    int blen = 0;
    if (expect > 0) {
        body = body_read(req, expect, &blen);
        if (!body || blen != expect)
            return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\",\"field\":\"trace\"}");
    }
    pt_t *trace = NULL;
    if (npts > 0) {
        trace = (pt_t *)heap_caps_calloc((size_t)npts, sizeof(pt_t),
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!trace) { free(body); return send_json(req, "500 Internal Server Error", "{\"ok\":0,\"error\":\"oom\"}"); }
        const float *f = (const float *)body;
        for (int i = 0; i < npts; i++) {
            float x, y;
            memcpy(&x, f + i * 2, sizeof(float));
            memcpy(&y, f + i * 2 + 1, sizeof(float));
            if (!isfinite(x) || !isfinite(y)) { x = 0; y = 0; }
            trace[i].x = x;
            trace[i].y = y;
        }
    }
    free(body);

    histrec_t rec;
    memset(&rec, 0, sizeof(rec));
    snprintf(rec.trackName, sizeof(rec.trackName), "%s", tn);
    snprintf(rec.date, sizeof(rec.date), "%s", date);
    rec.mode = mode;
    rec.duration = (float)duration;
    rec.lapCount = laps;
    int lapIndex[32];
    for (int i = 0; i < laps; i++) lapIndex[i] = i + 1;
    rec.lapTime = lap_times;
    rec.lapIndex = lapIndex;
    rec.bestTime = (float)best;
    rec.bestIndex = best_index;
    rec.hasBest = has_best != 0;
    rec.vehicle = vehicle;
    rec.trace = trace;
    rec.nTrace = npts;
    rec.raw_slot = -1;
    rec.legacy = true;
    rec.legacy_index = index;

    int slot = -1;
    log_import_result_t r = log_store_import_legacy(&rec, source_hash, index, &slot);
    ESP_LOGI(TAG, "log import '%s' laps=%d npts=%d -> %d slot=%d",
             tn, laps, npts, (int)r, slot);
    free(trace);
    char resp[256];
    switch (r) {
    case LOG_IMPORT_OK:
    case LOG_IMPORT_EXISTS:
        snprintf(resp, sizeof(resp),
                 "{\"ok\":1,\"exists\":%d,\"slot\":%d,\"legacy_index\":%d,"
                 "\"laps\":%d,\"npts\":%d}",
                 r == LOG_IMPORT_EXISTS ? 1 : 0, slot, index, laps, npts);
        return send_json(req, NULL, resp);
    case LOG_IMPORT_CONFLICT:
        return send_json(req, "409 Conflict", "{\"ok\":0,\"error\":\"version_conflict\"}");
    case LOG_IMPORT_FULL:
        return send_json(req, "507 Insufficient Storage", "{\"ok\":0,\"error\":\"storage_full\"}");
    case LOG_IMPORT_INVALID:
        return send_json(req, "400 Bad Request", "{\"ok\":0,\"error\":\"invalid_payload\"}");
    case LOG_IMPORT_IO:
    default:
        return send_json(req, "500 Internal Server Error", "{\"ok\":0,\"error\":\"storage_error\"}");
    }
}
