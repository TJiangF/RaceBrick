#include "gps.h"
#include "config.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <sys/time.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "gps";

#define GPS_UART  UART_NUM_1
#define NEO_ADDR  0x42      /* u-blox DDC / I2C address */

/* Probe order: 115200 first (new-board NEO-M9N / user-reported setting),
 * then u-blox default 38400, then the remaining standard rates.
 * 115200/38400 use a longer dwell (1400 ms) to cover a 1 Hz NMEA burst. */
static const int BAUDS[] = {115200, 38400, 9600, 57600, 230400, 4800, 460800, 921600};
static const int NBAUD = (int)(sizeof(BAUDS) / sizeof(BAUDS[0]));
static int s_baud_idx = 0;
static uint32_t s_ver_seq = 0;   /* increments on each valid UBX MON-VER reply */

static gps_state_t s_st;
static bool s_uart_ready = false;

static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_idev = NULL;

static bool ubx_send(uint8_t cls, uint8_t id, const uint8_t *payload, int n);

static char s_line[128];
static int  s_ln = 0;

static int  s_cur_hz = 0;          /* last programmed nav rate */
static bool s_rate_set = false;
static bool s_gps_bds_only = false;

/* ---- 1PPS (time pulse) capture ---- */
static volatile uint32_t s_pps_cnt = 0;
static volatile int64_t  s_pps_last_us = 0;
static volatile int64_t  s_pps_prev_us = 0;
static volatile int32_t  s_pps_period_us = 0;
static bool s_pps_inited = false;

static void IRAM_ATTR pps_isr(void *arg) {
    (void)arg;
    int64_t t = esp_timer_get_time();
    if (s_pps_prev_us) s_pps_period_us = (int32_t)(t - s_pps_prev_us);
    s_pps_prev_us = t;
    s_pps_last_us = t;
    s_pps_cnt++;
}

bool gps_pps_ok(void) {
    return s_pps_cnt > 0 && (esp_timer_get_time() - s_pps_last_us) < 3000000;
}
uint32_t gps_pps_count(void) { return s_pps_cnt; }
int gps_pps_period_ms(void) { return s_pps_period_us > 0 ? (int)(s_pps_period_us / 1000) : 0; }

static void gps_pps_init(void) {
    if (s_pps_inited) return;
#if PIN_GPS_TP >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_GPS_TP,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    gpio_config(&io);
    gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    gpio_isr_handler_add(PIN_GPS_TP, pps_isr, NULL);
    s_pps_inited = true;
    ESP_LOGI(TAG, "1PPS capture on GPIO%d", PIN_GPS_TP);
#else
    s_pps_inited = true;
    ESP_LOGW(TAG, "1PPS disabled (TP shares LCD_DC / not wired)");
#endif
}

gps_state_t *gps_get(void) { return &s_st; }

static void reset_counters(void) {
    s_st.bytes_rx = 0;
    s_st.sentences = 0;
    s_st.crc_errors = 0;
    s_st.last_rx_us = 0;
    s_ln = 0;
}

/* ================= NMEA parsing ================= */
static double nmea_deg(const char *dm, const char *hemi) {
    if (!dm || !*dm) return 0;
    double v = atof(dm);
    int deg = (int)(v / 100);
    double min = v - deg * 100.0;
    double d = deg + min / 60.0;
    if (hemi && (*hemi == 'S' || *hemi == 'W')) d = -d;
    return d;
}

/* read a 2-digit decimal field (HHMMSS / DDMMYY slices) */
static int nmea_u2(const char *p) { return (p[0] - '0') * 10 + (p[1] - '0'); }

/* hhmmss.sss -> microseconds since UTC midnight. */
static bool nmea_utc_time(const char *s, int *hh, int *mm, int *ss, uint64_t *tod_us) {
    if (!s || strlen(s) < 6) return false;
    for (int i = 0; i < 6; i++) if (s[i] < '0' || s[i] > '9') return false;
    int h = nmea_u2(s), m = nmea_u2(s + 2), sec = nmea_u2(s + 4);
    if (h > 23 || m > 59 || sec > 60) return false;
    double frac = 0;
    if (s[6] == '.') frac = atof(s + 6);
    if (frac < 0 || frac >= 1) frac = 0;
    uint64_t us = ((uint64_t)h * 3600u + (uint64_t)m * 60u + (uint64_t)sec) * 1000000u;
    us += (uint64_t)(frac * 1000000.0 + 0.5);
    if (hh) *hh = h; if (mm) *mm = m; if (ss) *ss = sec;
    if (tod_us) *tod_us = us;
    return true;
}

/* A new GNSS time is a new fix. GGA and RMC carrying the same second/fraction
 * must not increment twice, otherwise race_store records duplicate samples. */
static bool note_gnss_time(uint64_t tod_us) {
    /* NMEA and NAV-PVT can describe the same fix with a few ms of rounding
     * difference. Coalesce them; otherwise every GGA+RMC+PVT triplet would
     * create duplicate race samples. Returns true when a new fix epoch began. */
    const int64_t coalesce_us = 20000;
    if (!s_st.fix_time_valid ||
        llabs((long long)tod_us - (long long)s_st.fix_time_us) > coalesce_us) {
        s_st.fix_time_valid = true;
        s_st.fix_time_us = tod_us;
        s_st.fix_seq++;
        return true;
    }
    /* keep the latest (normally the more precise) timestamp */
    s_st.fix_time_us = tod_us;
    return false;
}

/* ---- per-fix snapshot queue (static ring, 32 entries) ---- */
static gps_fix_t s_fixq[GPS_FIX_QUEUE_LEN];
static int s_fixq_rd, s_fixq_wr, s_fixq_n;
static uint32_t s_fixq_dropped;

static void fix_snapshot(gps_fix_t *f) {
    f->lat = s_st.lat;
    f->lon = s_st.lon;
    f->alt = s_st.alt;
    f->speed_kmh = s_st.speed_kmh;
    f->hacc = s_st.hacc;
    f->hdop = s_st.hdop;
    f->course = s_st.course;
    f->fix_type = s_st.fix_type;
    f->fix_quality = s_st.fix_quality;
    f->sats_used = s_st.sats_used;
    f->fix_seq = s_st.fix_seq;
    f->fix_time_us = s_st.fix_time_us;
    f->has_pos = s_st.has_pos;
    f->fix_time_valid = s_st.fix_time_valid;
}

/* new_fix=true: a new fix epoch just began -> push. false: another message
 * for the same coalesced fix (e.g. GGA then RMC/PVT) -> refresh the tail. */
static void fix_queue_commit(bool new_fix) {
    if (!s_st.fix_time_valid || s_st.fix_seq == 0) return;
    gps_fix_t snap;
    fix_snapshot(&snap);
    if (new_fix) {
        if (s_fixq_n >= GPS_FIX_QUEUE_LEN) {
            s_fixq_rd = (s_fixq_rd + 1) % GPS_FIX_QUEUE_LEN;
            s_fixq_n--;
            s_fixq_dropped++;
            if (s_fixq_dropped == 1 || (s_fixq_dropped % 50u) == 0)
                ESP_LOGW(TAG, "fix queue overflow: dropped=%lu (len=%d)",
                         (unsigned long)s_fixq_dropped, GPS_FIX_QUEUE_LEN);
        }
        s_fixq[s_fixq_wr] = snap;
        s_fixq_wr = (s_fixq_wr + 1) % GPS_FIX_QUEUE_LEN;
        s_fixq_n++;
    } else if (s_fixq_n > 0) {
        int last = (s_fixq_wr + GPS_FIX_QUEUE_LEN - 1) % GPS_FIX_QUEUE_LEN;
        if (s_fixq[last].fix_seq == snap.fix_seq) s_fixq[last] = snap;
    }
}

bool gps_fix_next(gps_fix_t *out) {
    if (s_fixq_n <= 0) return false;
    if (out) *out = s_fixq[s_fixq_rd];
    s_fixq_rd = (s_fixq_rd + 1) % GPS_FIX_QUEUE_LEN;
    s_fixq_n--;
    return true;
}

int gps_fix_queue_count(void) { return s_fixq_n; }
uint32_t gps_fix_dropped(void) { return s_fixq_dropped; }

void gps_fix_queue_clear(void) {
    s_fixq_rd = s_fixq_wr = s_fixq_n = 0;
}

void gps_fix_queue_keep_latest(void) {
    if (s_fixq_n <= 1) return;
    int last = (s_fixq_wr + GPS_FIX_QUEUE_LEN - 1) % GPS_FIX_QUEUE_LEN;
    s_fixq[0] = s_fixq[last];
    s_fixq_rd = 0;
    s_fixq_wr = 1;
    s_fixq_n = 1;
}

#ifdef ROW_DEBUG
bool gps_dbg_fix_push(const gps_fix_t *fix) {
    if (!fix) return false;
    if (s_fixq_n >= GPS_FIX_QUEUE_LEN) {
        s_fixq_rd = (s_fixq_rd + 1) % GPS_FIX_QUEUE_LEN;
        s_fixq_n--;
        s_fixq_dropped++;
    }
    s_fixq[s_fixq_wr] = *fix;
    s_fixq_wr = (s_fixq_wr + 1) % GPS_FIX_QUEUE_LEN;
    s_fixq_n++;
    return true;
}

void gps_dbg_fix_restore_dropped(uint32_t v) { s_fixq_dropped = v; }
#endif

static gps_sat_t *sat_find_sys(char sys, int prn) {
    for (int i = 0; i < s_st.nsat; i++)
        if (s_st.sats[i].prn == prn && s_st.sats[i].sys == sys) return &s_st.sats[i];
    if (s_st.nsat < GPS_NSAT) {
        gps_sat_t *s = &s_st.sats[s_st.nsat++];
        memset(s, 0, sizeof(*s));
        s->prn = prn;
        s->sys = sys;
        return s;
    }
    return NULL;
}
static gps_sat_t *sat_find_prn(int prn) {
    for (int i = 0; i < s_st.nsat; i++) if (s_st.sats[i].prn == prn) return &s_st.sats[i];
    return NULL;
}

static void push_raw(const char *line) {
    for (int i = 7; i >= 1; i--) memcpy(s_st.raw[i], s_st.raw[i - 1], sizeof(s_st.raw[i]));
    strncpy(s_st.raw[0], line, sizeof(s_st.raw[0]) - 1);
    s_st.raw[0][sizeof(s_st.raw[0]) - 1] = 0;
    if (s_st.raw_n < 8) s_st.raw_n++;
}

static int parse_fields(char *line, char **f, int maxf) {
    int n = 0;
    char *p = line;
    if (*p == '$') p++;
    f[n++] = p;
    while (*p && n < maxf) {
        if (*p == ',' || *p == '*') {
            bool star = (*p == '*');
            *p = 0;
            if (star) break;
            f[n++] = p + 1;
        }
        p++;
    }
    return n;
}

static bool check_crc(const char *line) {
    const char *star = strchr(line, '*');
    if (!star) return false;
    uint8_t c = 0;
    for (const char *p = line + 1; p < star; p++) c ^= (uint8_t)*p;
    unsigned got = 0;
    if (sscanf(star + 1, "%x", &got) != 1) return false;
    return (uint8_t)got == c;
}

static void handle_line(const char *raw) {
    strncpy(s_st.last_line, raw, sizeof(s_st.last_line) - 1);
    s_st.last_line[sizeof(s_st.last_line) - 1] = 0;
    push_raw(raw);

    if (raw[0] != '$') return;
    if (!check_crc(raw)) { s_st.crc_errors++; return; }
    s_st.sentences++;

    char buf[128];
    strncpy(buf, raw, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    char *f[24];
    int nf = parse_fields(buf, f, 24);
    if (nf < 2) return;
    const char *id = f[0];
    size_t idlen = strlen(id);
    if (idlen < 5) return;               /* e.g. "GNGGA" / "GBGSV" = 5 chars */
    const char *type = id + idlen - 3;   /* "GGA" / "GSV" / ... */

    if (!strcmp(type, "GGA")) {
        snprintf(s_st.last_gga, sizeof s_st.last_gga, "%s", raw);
        if (nf > 8) {
            int hh, mm2, ss;
            uint64_t tod = 0;
            bool time_ok = false, new_fix = false;
            if (nmea_utc_time(f[1], &hh, &mm2, &ss, &tod)) {
                s_st.has_time = true;
                s_st.utc_h = hh; s_st.utc_m = mm2; s_st.utc_s = ss;
                new_fix = note_gnss_time(tod);
                time_ok = true;
            }
            if (f[2][0]) { s_st.lat = nmea_deg(f[2], f[3]); s_st.has_pos = true; }
            if (f[4][0]) s_st.lon = nmea_deg(f[4], f[5]);
            int q = atoi(f[6]);
            s_st.fix_quality = q;
            int ns = atoi(f[7]);
            if (q > 0 && ns > 0) s_st.sats_used = ns;  /* don't let no-fix samples (numSats=0) zero it */
            s_st.hdop = atof(f[8]);
            if (nf > 9) s_st.alt = atof(f[9]);
            if (time_ok) fix_queue_commit(new_fix);
        }
    } else if (!strcmp(type, "RMC")) {
        if (nf > 8) {
            int hh, mm2, ss;
            uint64_t tod = 0;
            bool time_ok = false, new_fix = false;
            if (nmea_utc_time(f[1], &hh, &mm2, &ss, &tod)) {
                s_st.has_time = true;
                s_st.utc_h = hh; s_st.utc_m = mm2; s_st.utc_s = ss;
                new_fix = note_gnss_time(tod);
                time_ok = true;
            }
            if (f[3][0]) { s_st.lat = nmea_deg(f[3], f[4]); s_st.has_pos = true; }
            if (f[5][0]) s_st.lon = nmea_deg(f[5], f[6]);
            s_st.speed_kmh = atof(f[7]) * 1.852f;
            if (nf > 8 && f[8][0]) s_st.course = atof(f[8]);
            if (nf > 9 && f[9][0] && strlen(f[9]) >= 6) {
                s_st.day = nmea_u2(f[9]); s_st.month = nmea_u2(f[9] + 2); s_st.year = 2000 + nmea_u2(f[9] + 4);
            }
            if (time_ok) fix_queue_commit(new_fix);
        }
    } else if (!strcmp(type, "GSA")) {
        snprintf(s_st.last_gsa, sizeof(s_st.last_gsa), "%s", raw);
        if (nf > 2) {
            int ft = atoi(f[2]);
            s_st.fix_type = (ft == 3) ? 2 : (ft == 2) ? 1 : 0;
            /* u-blox emits one GSA per constellation (all tagged GNGSA), with a
             * trailing systemID field (NMEA 4.10+): 1=GPS 2=GLO 3=GAL 4=BDS 5=QZSS.
             * Only clear/set THAT system's used flags, otherwise each sentence
             * zeroes the others and the per-system counts flicker. */
            char sys = 0;
            if (nf > 18) {
                switch (atoi(f[18])) {
                case 1: sys = 'P'; break; case 2: sys = 'L'; break; case 3: sys = 'A'; break;
                case 4: sys = 'B'; break; case 5: sys = 'Q'; break;
                }
            } else {
                switch (id[1]) {
                case 'P': sys = 'P'; break; case 'L': sys = 'L'; break; case 'A': sys = 'A'; break;
                case 'B': sys = 'B'; break; case 'Q': sys = 'Q'; break;
                }
            }
            for (int i = 0; i < s_st.nsat; i++)
                if (!sys || s_st.sats[i].sys == sys) s_st.sats[i].used = false;
            for (int i = 3; i < 15 && i < nf; i++) {
                if (!f[i][0]) continue;
                int prn = atoi(f[i]);
                gps_sat_t *s = sys ? sat_find_sys(sys, prn) : sat_find_prn(prn);
                if (s) s->used = true;
            }
        }
    } else if (!strcmp(type, "GSV")) {
        char sys = id[1]; /* G P/ B/ A/ L/ Q */
        for (int i = 4; i + 3 < nf; i += 4) {
            if (!f[i][0]) continue;
            gps_sat_t *s = sat_find_sys(sys, atoi(f[i]));
            if (!s) continue;
            s->seen = true;
            s->el = atoi(f[i + 1]);
            s->az = atoi(f[i + 2]);
            s->snr = f[i + 3][0] ? atoi(f[i + 3]) : 0;
        }
    } else if (!strcmp(type, "VTG")) {
        if (nf > 7 && f[7][0]) s_st.speed_kmh = atof(f[7]);
    } else if (!strcmp(type, "GLL")) {
        s_st.gll_count++;
    } else if (!strcmp(type, "TXT")) {
        snprintf(s_st.last_txt, sizeof(s_st.last_txt), "%s", raw);
        if (strstr(raw, "too strong")) s_st.txt_toostrong = true;
    }
}

/* ---- UBX binary framing (mixed with NMEA on the same stream) ---- */
static uint8_t s_ubx[200];
static int s_ubx_n = 0, s_ubx_need = 0, s_ubx_state = 0; /* 0 idle 1 B5 2 hdr 3 body */

static char gnss_sys_char(int gnssId) {
    switch (gnssId) {
    case 0: return 'P'; case 1: return 'S'; case 2: return 'A'; case 3: return 'B';
    case 4: return 'I'; case 5: return 'Q'; case 6: return 'L'; default: return '?';
    }
}

static void ubx_navsat(const uint8_t *p, int len) {
    if (len < 8) return;
    int n = p[5];
    for (int i = 0; i < n; i++) {
        int off = 8 + i * 12;
        if (off + 12 > len) break;
        const uint8_t *s = p + off;
        char sys = gnss_sys_char(s[0]);
        gps_sat_t *st = sat_find_sys(sys, s[1]);
        if (!st) continue;
        uint32_t fl = (uint32_t)s[8] | ((uint32_t)s[9] << 8) | ((uint32_t)s[10] << 16) | ((uint32_t)s[11] << 24);
        st->seen = true; st->ubx = true;
        st->snr = s[2];
        st->el = (int8_t)s[3];
        st->az = (int16_t)(s[4] | (s[5] << 8));
        st->used = (fl & 1) != 0;
        st->eph = (fl & 0x100) != 0;
        st->orbit = (fl >> 4) & 0x07;
    }
    s_st.have_navsat = true;
}

static void ubx_monhw(const uint8_t *p, int len) {
    if (len < 46) return;
    s_st.ant_status = p[20];
    s_st.ant_power = p[21];
    s_st.jam_state = (p[22] >> 2) & 0x03;
    s_st.jam_ind = p[45];
    s_st.have_monhw = true;
}

static uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int32_t rd_i32(const uint8_t *p) { return (int32_t)rd_u32(p); }

/* UBX-NAV-PVT (class 0x01, id 0x07), payload is 92 bytes.
 * This is the preferred timing source: precise UTC fields + nano remainder. */
static void ubx_navpvt(const uint8_t *p, int len) {
    if (len < 92) return;
    int year = rd_u16(p + 4);
    int month = p[6], day = p[7];
    int hour = p[8], minute = p[9], second = p[10];
    uint8_t valid = p[11];
    int32_t nano = rd_i32(p + 16);
    int fix_type = p[20];
    int num_sv = p[23];

    if (valid & 0x01) {
        s_st.year = year; s_st.month = month; s_st.day = day;
    }
    bool time_ok = false, new_fix = false;
    if (valid & 0x02) {
        int sec = second;
        int32_t ns = nano;
        if (ns < 0) { sec--; ns += 1000000000; }
        if (sec < 0) sec = 0;
        if (sec > 60) sec = 60;
        uint64_t tod = ((uint64_t)hour * 3600u + (uint64_t)minute * 60u + (uint64_t)sec) * 1000000u +
                       (uint64_t)(ns / 1000);
        s_st.has_time = true;
        s_st.utc_h = hour; s_st.utc_m = minute; s_st.utc_s = sec;
        new_fix = note_gnss_time(tod);
        time_ok = true;
    }
    /* Position fields are meaningful for 2D/3D fixes. */
    if (fix_type >= 2) {
        int32_t lat = rd_i32(p + 28), lon = rd_i32(p + 24);
        s_st.lat = (double)lat * 1e-7;
        s_st.lon = (double)lon * 1e-7;
        s_st.alt = (float)(rd_i32(p + 36) / 1000.0);
        s_st.has_pos = true;
        s_st.fix_type = fix_type >= 3 ? 2 : 1;
        s_st.fix_quality = 1;
        s_st.sats_used = num_sv;
        s_st.hdop = rd_u16(p + 76) / 100.0f;
        s_st.hacc = rd_u32(p + 40) * 0.001f;  /* NAV-PVT hAcc is millimetres */
        s_st.speed_kmh = (float)rd_i32(p + 60) * 0.0036f;
        s_st.course = (float)rd_i32(p + 64) * 1e-5f;
    }
    if (!s_st.pvt_ok) ESP_LOGI(TAG, "NAV-PVT active (precise UTC + position)");
    s_st.pvt_ok = true;
    if (time_ok) fix_queue_commit(new_fix);
}

static void ubx_process(const uint8_t *f, int n) {
    if (n < 8) return;
    uint8_t cls = f[2], id = f[3];
    int len = f[4] | (f[5] << 8);
    if (6 + len + 2 > n) return;
    uint8_t a = 0, b = 0;
    for (int i = 2; i < 6 + len; i++) { a += f[i]; b += a; }
    if (a != f[6 + len] || b != f[7 + len]) return;
    const uint8_t *p = f + 6;
    if (cls == 0x0A && id == 0x04) {
        /* MON-VER reply is >= 40 bytes (30-byte swVersion + 10 hwVersion +
         * extensions). Reject the 8-byte poll frame (which can be echoed back
         * as noise/TX crosstalk) and other short bogus frames. */
        if (len < 30) return;
        int m = len < 30 ? len : 30;
        memcpy(s_st.ver, p, m); s_st.ver[m] = 0; s_st.have_ver = true;
        s_ver_seq++;
    } else if (cls == 0x01 && id == 0x07) {
        ubx_navpvt(p, len);
    } else if (cls == 0x01 && id == 0x35) {
        ubx_navsat(p, len);
    } else if (cls == 0x0A && id == 0x09) {
        ubx_monhw(p, len);
    }
}

static void feed_ubx_byte(uint8_t c) {
    switch (s_ubx_state) {
    case 0: if (c == 0xB5) { s_ubx[0] = c; s_ubx_n = 1; s_ubx_state = 1; } break;
    case 1: if (c == 0x62) { s_ubx[s_ubx_n++] = c; s_ubx_state = 2; } else s_ubx_state = 0; break;
    case 2: s_ubx[s_ubx_n++] = c;
        if (s_ubx_n == 6) {
            int len = s_ubx[4] | (s_ubx[5] << 8);
            s_ubx_need = 6 + len + 2;
            s_ubx_state = (s_ubx_need <= (int)sizeof(s_ubx)) ? 3 : 0;
        }
        break;
    case 3: s_ubx[s_ubx_n++] = c;
        if (s_ubx_n >= s_ubx_need) { ubx_process(s_ubx, s_ubx_n); s_ubx_state = 0; }
        break;
    }
}

static void feed(const uint8_t *buf, int r) {
    s_st.bytes_rx += r;
    s_st.last_rx_us = (uint64_t)esp_timer_get_time();
    for (int i = 0; i < r; i++) {
        uint8_t c = buf[i];
        if (s_ubx_state != 0) { feed_ubx_byte(c); continue; }
        if (c == 0xB5) { s_ln = 0; feed_ubx_byte(c); continue; }
        if (c == '\n' || c == '\r') {
            if (s_ln > 0) { s_line[s_ln] = 0; handle_line(s_line); s_ln = 0; }
        } else if (s_ln < (int)sizeof(s_line) - 1) {
            s_line[s_ln++] = (char)c;
        } else {
            s_ln = 0;
        }
    }
}

/* ================= transports ================= */
static void apply_baud(int baud) {
    uart_set_baudrate(GPS_UART, baud);
    uart_flush_input(GPS_UART);
    s_st.baud = baud;
}

void gps_begin_uart_pins(int rx, int tx) {
    if (!s_st.inited) { memset(&s_st, 0, sizeof(s_st)); s_st.fix_type = -1; }
    if (!s_uart_ready) {
        uart_driver_install(GPS_UART, 4096, 0, 0, NULL, 0);
        s_uart_ready = true;
    }
    uart_config_t cfg = {
        .baud_rate = BAUDS[s_baud_idx],
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    uart_param_config(GPS_UART, &cfg);
    uart_set_pin(GPS_UART, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    s_st.inited = true;
    s_st.source = 0;
    gps_pps_init();
    reset_counters();
    apply_baud(BAUDS[s_baud_idx]);
    ESP_LOGI(TAG, "GPS UART ESP_RX=%d ESP_TX=%d @ %d", rx, tx, BAUDS[s_baud_idx]);
    ubx_send(0x0A, 0x04, NULL, 0);   /* MON-VER poll to confirm TX works */
}

void gps_begin(void) {
    /* Already streaming on UART (e.g. entering GPS DEBUG): keep the current
     * verified baud/counters/raw stream instead of reconfiguring/flushing. */
    if (s_st.inited && s_st.source == 0 && s_uart_ready) return;
    /* 6.0: ESP TX=IO9 (PIN_GPS_TX), ESP RX=IO10 (PIN_GPS_RX); 1PPS IO18 */
    gps_begin_uart_pins(PIN_GPS_RX, PIN_GPS_TX);
}

void gps_scan_i2c(void) {
    if (!s_bus) return;
    s_st.i2c_found = 0;
    for (int a = 0x08; a < 0x78 && s_st.i2c_found < (int)sizeof(s_st.i2c_addrs); a++) {
        if (i2c_master_probe(s_bus, a, 30) == ESP_OK)
            s_st.i2c_addrs[s_st.i2c_found++] = (uint8_t)a;
    }
    ESP_LOGI(TAG, "I2C scan: %d device(s)", s_st.i2c_found);
    for (int i = 0; i < s_st.i2c_found; i++) ESP_LOGI(TAG, "  found 0x%02X", s_st.i2c_addrs[i]);
}

void gps_begin_i2c(void) {
    if (!s_st.inited) { memset(&s_st, 0, sizeof(s_st)); s_st.fix_type = -1; s_st.inited = true; }
    if (!s_bus) {
        i2c_master_bus_config_t bc = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = PIN_I2C_SDA,
            .scl_io_num = PIN_I2C_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        esp_err_t e = i2c_new_master_bus(&bc, &s_bus);
        if (e != ESP_OK) { ESP_LOGE(TAG, "i2c bus init: %s", esp_err_to_name(e)); return; }
    }
    if (!s_idev) {
        i2c_device_config_t dc = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = NEO_ADDR,
            .scl_speed_hz = 100000,
        };
        if (i2c_master_bus_add_device(s_bus, &dc, &s_idev) != ESP_OK) {
            ESP_LOGE(TAG, "i2c add 0x42 failed"); s_idev = NULL;
        }
    }
    s_st.inited = true;
    s_st.source = 1;
    reset_counters();
    gps_scan_i2c();
    /* poll UBX-MON-VER once to confirm the module answers UBX polls */
    ubx_send(0x0A, 0x04, NULL, 0);
    ESP_LOGI(TAG, "GPS I2C SDA=%d SCL=%d, %d dev found", PIN_I2C_SDA, PIN_I2C_SCL, s_st.i2c_found);
}

void gps_toggle_source(void) {
    if (s_st.source == 1) gps_begin();
    else gps_begin_i2c();
}

void gps_next_baud(void) {
    if (s_st.source == 1) { gps_scan_i2c(); return; }
    s_baud_idx = (s_baud_idx + 1) % NBAUD;
    apply_baud(BAUDS[s_baud_idx]);
    s_st.sentences = 0;
    s_st.crc_errors = 0;
    s_st.bytes_rx = 0;
    ESP_LOGI(TAG, "GPS baud -> %d", BAUDS[s_baud_idx]);
}

static const char *ant_str(int s) {
    switch (s) {
    case 0: return "INIT"; case 1: return "DONTKNOW"; case 2: return "OK";
    case 3: return "SHORT"; case 4: return "OPEN"; default: return "?";
    }
}

void gps_dump(void) {
    gps_state_t *g = &s_st;
    ESP_LOGI(TAG, "%s FIX %d  used %d  vis %d  NMEA %lu  UTC %02d:%02d:%02d.%03d  SEQ %lu  ANT %s  pwr %s  JAM %d/%d  PPS %dms/%lu  VER %.12s  GLL %lu",
             g->source == 1 ? "I2C" : "UART", g->fix_type, g->sats_used, g->sats_visible,
             (unsigned long)g->sentences,
             g->utc_h, g->utc_m, g->utc_s, (int)((g->fix_time_us % 1000000u) / 1000u),
             (unsigned long)g->fix_seq,
             g->have_monhw ? ant_str(g->ant_status) : "?",
             g->have_monhw ? (g->ant_power == 1 ? "ON" : (g->ant_power == 0 ? "OFF" : "?")) : "?",
             g->jam_ind, g->jam_state, gps_pps_period_ms(), (unsigned long)gps_pps_count(),
             g->have_ver ? g->ver : "-",
             (unsigned long)g->gll_count);

    /* BeiDou only.  format  B<prn>:<SNR>[*used][E=has ephemeris] */
    char line[150];
    int p = 0, n = 0;
    for (int i = 0; i < g->nsat; i++) {
        gps_sat_t *s = &g->sats[i];
        if (s->sys != 'B' || !s->seen || s->snr <= 0) continue;
        int room = (int)sizeof(line) - p;
        if (room < 16) break;                 /* leave room for NUL */
        int w = snprintf(line + p, (size_t)room, " B%d:%d%s%s",
                         s->prn, s->snr, s->used ? "*" : "", s->eph ? "E" : "");
        if (w < 0) break;
        if (w >= room) { p += room - 1; break; }  /* truncated: stop, stay in-bounds */
        p += w;
        n++;
    }
    line[p] = 0;
    ESP_LOGI(TAG, "BDS %d sv:%s", n, line);
    ESP_LOGI(TAG, "  GGA %s", g->last_gga);
    if (g->txt_toostrong) ESP_LOGW(TAG, "  !! RF INPUT TOO STRONG (front-end saturation) : %s", g->last_txt);
    else if (g->last_txt[0]) ESP_LOGI(TAG, "  TXT %s", g->last_txt);
}

/* ---- UBX send.
 * I2C (DDC) per u-blox 3.7.2.3: write the RAW UBX bytes to the 7-bit device
 * address (no register byte, >=2 bytes, STOP at the end). Reads use the
 * 0xFF(count)/0xFD(data) registers. UART: just write the UBX frame. ---- */
static bool ubx_send(uint8_t cls, uint8_t id, const uint8_t *payload, int n) {
    if (n > 56) return false;
    uint8_t buf[64];
    int k = 0;
    buf[k++] = 0xB5; buf[k++] = 0x62;
    buf[k++] = cls; buf[k++] = id;
    buf[k++] = (uint8_t)(n & 0xFF); buf[k++] = (uint8_t)(n >> 8);
    uint8_t a = 0, b = 0;
    /* UBX Fletcher checksum covers class..payload, NOT the 0xB5 0x62 sync bytes */
    for (int i = 2; i < k; i++) { a += buf[i]; b += a; }
    for (int i = 0; i < n; i++) { buf[k++] = payload[i]; a += payload[i]; b += a; }
    buf[k++] = a; buf[k++] = b;
    if (s_st.source == 1) {
        if (!s_idev) return false;
        return i2c_master_transmit(s_idev, buf, k, 200) == ESP_OK;
    }
    return uart_write_bytes(GPS_UART, buf, k) == k;
}

void gps_cfg_gps_bds(void) {
    /* Works on both UART and I2C/DDC (ubx_send picks the transport). */
    /* 6 config blocks: gnssId,resTrkCh,maxTrkCh,reserved, flags(LE: bit0=enable) */
    uint8_t p[4 + 6 * 8];
    int k = 0;
    p[k++] = 0x00;               /* msgVer */
    p[k++] = 0x00;               /* numTrkChHw (ro) */
    p[k++] = 0xFF;               /* numTrkChUse = all */
    p[k++] = 0x06;               /* numConfigBlocks */
    struct { uint8_t id, res, max; uint32_t flags; } blk[6] = {
        {0, 8, 16, 0x00010001},  /* GPS   enable */
        {1, 1, 3,  0x00000000},  /* SBAS  off */
        {2, 4, 8,  0x00000000},  /* GAL   off */
        {3, 6, 12, 0x00010001},  /* BDS   enable */
        {5, 0, 3,  0x00000000},  /* QZSS  off */
        {6, 8, 14, 0x00000000},  /* GLO   off */
    };
    for (int i = 0; i < 6; i++) {
        p[k++] = blk[i].id; p[k++] = blk[i].res; p[k++] = blk[i].max; p[k++] = 0;
        p[k++] = (uint8_t)(blk[i].flags);
        p[k++] = (uint8_t)(blk[i].flags >> 8);
        p[k++] = (uint8_t)(blk[i].flags >> 16);
        p[k++] = (uint8_t)(blk[i].flags >> 24);
    }
    bool ok = ubx_send(0x06, 0x3E, p, k);
    ESP_LOGI(TAG, "UBX-CFG-GNSS (GPS+BDS only): %s", ok ? "sent" : "FAILED");
    /* Hot restart keeps the baud/message/rate configuration while the new
     * constellation mask takes effect. Do not clear BBR here. */
    uint8_t rst[4] = {0x00, 0x00, 0x02, 0x00};  /* navBbrMask=0, mode=2 (GNSS start) */
    ubx_send(0x06, 0x04, rst, 4);
}

static int64_t s_last_poll_us = 0;

void gps_disable_gll(void) {
    /* CFG-MSG payload = msgClass, msgID, rate[6] (I2C, UART1, UART2, USB, SPI, res) */
    uint8_t p[8] = {0xF0, 0x01, 0, 0, 0, 0, 0, 0};   /* NMEA GLL, all ports rate 0 */
    bool ok = ubx_send(0x06, 0x01, p, 8);
    ESP_LOGI(TAG, "UBX-CFG-MSG disable GLL (8B): %s (gll_count=%lu)",
             ok ? "sent" : "FAILED", (unsigned long)s_st.gll_count);
}

void gps_restart(void) {
    /* navBbrMask=0xFFFF (clear all -> cold), resetMode=0x02 (controlled GNSS start) */
    uint8_t rst[4] = {0xFF, 0xFF, 0x02, 0x00};
    ubx_send(0x06, 0x04, rst, 4);
    ESP_LOGI(TAG, "GNSS restart (cold) sent on %s", s_st.source == 1 ? "I2C" : "UART");
}

static bool s_time_set;
static int64_t utc_days_epoch(int y, int m, int d) {
    /* Howard Hinnant's civil-date conversion, valid for modern dates. */
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)(era * 146097 + (int)doe - 719468) * 86400;
}

static void note_system_time(void) {
    if (s_time_set) return;
    if (s_st.year < 2024 || s_st.year > 2100 ||
        s_st.month < 1 || s_st.month > 12 ||
        s_st.day < 1 || s_st.day > 31) return;
    int64_t epoch = utc_days_epoch(s_st.year, s_st.month, s_st.day) +
                    (int64_t)s_st.utc_h * 3600 + (int64_t)s_st.utc_m * 60 + s_st.utc_s;
    struct timeval tv = { .tv_sec = (time_t)epoch, .tv_usec = 0 };
    if (settimeofday(&tv, NULL) == 0) {
        s_time_set = true;
        ESP_LOGI(TAG, "system UTC set from GNSS: %04d-%02d-%02d %02d:%02d:%02d",
                 s_st.year, s_st.month, s_st.day, s_st.utc_h, s_st.utc_m, s_st.utc_s);
    }
}

void gps_poll(void) {
    if (!s_st.inited) return;
    note_system_time();
    int64_t now = esp_timer_get_time();
    if (now - s_last_poll_us > 2000000) {
        s_last_poll_us = now;
        ubx_send(0x01, 0x35, NULL, 0);   /* UBX-NAV-SAT poll */
        ubx_send(0x0A, 0x09, NULL, 0);   /* UBX-MON-HW poll */
    }
    if (s_st.source == 1) {
        if (!s_idev) return;
        for (int k = 0; k < 4; k++) {
            uint8_t reg = 0xFF, cnt[2];
            if (i2c_master_transmit_receive(s_idev, &reg, 1, cnt, 2, 30) != ESP_OK) break;
            int avail = ((cnt[0] << 8) | cnt[1]) & 0xFFFF;
            if (avail <= 0) break;
            if (avail > 128) avail = 128;
            uint8_t reg2 = 0xFD, buf[128];
            if (i2c_master_transmit_receive(s_idev, &reg2, 1, buf, avail, 50) != ESP_OK) break;
            feed(buf, avail);
        }
    } else {
        uint8_t buf[256];
        for (;;) {
            int r = uart_read_bytes(GPS_UART, buf, sizeof(buf), 0);
            if (r <= 0) break;
            feed(buf, r);
        }
    }
    int vis = 0;
    for (int i = 0; i < s_st.nsat; i++) if (s_st.sats[i].seen && s_st.sats[i].snr > 0) vis++;
    s_st.sats_visible = vis;
}

/* ---- runtime GPS output rate ----
 * The module may be at its 38400 default or at whatever baud an earlier run
 * left it at (BBR survives an ESP reset), so probe the bauds first. Then
 * normalise UART1 to 115200 and program measRate + NMEA sentence rates.
 * NOTE: ubx_send() must exclude the 0xB5 0x62 sync bytes from the checksum,
 * otherwise the module silently drops every UBX frame.
 */
static void ubx_cfg_msg_cls(uint8_t cls, uint8_t id, uint8_t r_i2c, uint8_t r_u1,
                           uint8_t r_u2, uint8_t r_usb, uint8_t r_spi) {
    uint8_t p[8] = {cls, id, r_i2c, r_u1, r_u2, r_usb, r_spi, 0};
    ubx_send(0x06, 0x01, p, 8);
}
static void ubx_cfg_msg(uint8_t id, uint8_t r_i2c, uint8_t r_u1, uint8_t r_u2, uint8_t r_usb, uint8_t r_spi) {
    ubx_cfg_msg_cls(0xF0, id, r_i2c, r_u1, r_u2, r_usb, r_spi);
}

/* UBX-CFG-TP5: 1 Hz, 100 ms pulse, rising edge, aligned to UTC (1PPS). */
static void ubx_tp5_1pps(void) {
    uint8_t p[32];
    memset(p, 0, sizeof p);
    p[0] = 0; p[1] = 1;                             /* tpIdx 0, version 1 */
    p[8] = 1; p[12] = 1;                            /* freqPeriod/Lock = 1 Hz */
    p[16] = 0xA0; p[17] = 0x86; p[18] = 0x01;       /* pulseLen 100000 us */
    p[20] = 0xA0; p[21] = 0x86; p[22] = 0x01;
    p[28] = 0x4B;                                   /* active|lock|isFreq|polarity */
    ubx_send(0x06, 0x05, p, 32);
}

/* Light-weight rate change: no baud scan, just NAV rate + sentence rates. */
void gps_set_nav_rate(int hz) {
    if (!s_st.inited || s_st.source != 0) return;
    if (hz != 1 && hz != 5 && hz != 10 && hz != 25) hz = 1;
    if (s_rate_set && hz == s_cur_hz) {
        if (hz == 25 && !s_gps_bds_only) {
            gps_cfg_gps_bds();
            s_gps_bds_only = true;
        }
        return;
    }
    uint16_t meas = (uint16_t)(1000 / hz);
    uint8_t rate[6] = {(uint8_t)(meas & 0xFF), (uint8_t)(meas >> 8), 0x01, 0x00, 0x01, 0x00};
    ubx_send(0x06, 0x08, rate, 6);
    ubx_cfg_msg(0x00, 0, 1, 0, 0, 0);        /* GGA: 1 Hz backup */
    ubx_cfg_msg(0x04, 0, 1, 0, 0, 0);        /* RMC: 1 Hz backup */
    ubx_cfg_msg(0x02, 0, 1, 0, 0, 0);        /* GSA: 1 Hz (was hz) */
    ubx_cfg_msg(0x03, 0, 1, 0, 0, 0);        /* GSV: 1 Hz (was hz; saves bandwidth) */
    ubx_cfg_msg(0x05, 0, 0, 0, 0, 0);        /* VTG: off */
    ubx_cfg_msg(0x01, 0, 0, 0, 0, 0);        /* GLL: off */
    /* NAV-PVT is the only 25 Hz stream (precise timing/position source). */
    ubx_cfg_msg_cls(0x01, 0x07, 0, (uint8_t)hz, 0, 0, 0);
    if (hz == 25 && !s_gps_bds_only) {
        gps_cfg_gps_bds();
        s_gps_bds_only = true;
        ESP_LOGI(TAG, "GNSS constellations restricted to GPS + BeiDou");
    }
    s_cur_hz = hz;
    s_rate_set = true;
    ESP_LOGI(TAG, "nav rate -> %d Hz", hz);
}

/* ---- Robust baud scan / manual baud / diagnostics ---- */
static int baud_dwell_ms(int baud) {
    return (baud == 115200 || baud == 38400) ? 1400 : 650;
}

bool gps_scan_bauds(gps_scan_info_t *out, int max_out) {
    if (s_st.source == 1) {
        ESP_LOGW(TAG, "GPS scan skipped: I2C source active");
        return false;
    }
    if (!s_uart_ready) return false;
    /* Old UBX VER/reply state must not satisfy the new scan. */
    s_st.have_ver = false;
    s_st.ver[0] = 0;
    s_st.raw_n = 0;
    s_st.last_line[0] = 0;
    s_st.last_gga[0] = 0;
    int found = -1;
    int nres = 0;
    for (int i = 0; i < NBAUD; i++) {
        int baud = BAUDS[i];
        int dwell = baud_dwell_ms(baud);
        s_baud_idx = i;
        reset_counters();
        s_st.raw_n = 0;
        s_st.last_line[0] = 0;
        s_st.last_gga[0] = 0;
        s_ln = 0;
        s_ubx_state = 0;
        s_ubx_n = 0;
        apply_baud(baud);
        uint32_t v0 = s_ver_seq;
        uint32_t s0 = s_st.sentences;
        ubx_send(0x0A, 0x04, NULL, 0);            /* MON-VER poll (start) */
        int64_t t0 = esp_timer_get_time();
        bool mid_sent = false;
        while ((esp_timer_get_time() - t0) < (int64_t)dwell * 1000) {
            gps_poll();
            int64_t el = esp_timer_get_time() - t0;
            if (!mid_sent && el >= (int64_t)dwell * 500) {
                mid_sent = true;
                ubx_send(0x0A, 0x04, NULL, 0);    /* MON-VER poll (mid) */
            }
            bool ubx_new = (s_ver_seq != v0);
            bool ok = ubx_new || (s_st.sentences > s0);
            if (ok) {
                ESP_LOGI(TAG, "GPS found @ %d baud (%s)", baud,
                         ubx_new ? "UBX ok" : "NMEA only, no UBX reply");
                if (out && nres < max_out) {
                    out[nres].baud = baud;
                    out[nres].bytes_rx = s_st.bytes_rx;
                    out[nres].sentences = s_st.sentences;
                    out[nres].crc_errors = s_st.crc_errors;
                    out[nres].ubx_reply = ubx_new;
                    out[nres].ok = true;
                    nres++;
                }
                found = i;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (found >= 0) break;
        bool ubx_new = (s_ver_seq != v0);
        ESP_LOGI(TAG, "GPS scan @ %d baud: no valid data (rx=%lu bytes, nmea=%lu, crc=%lu)",
                 baud, (unsigned long)s_st.bytes_rx, (unsigned long)s_st.sentences,
                 (unsigned long)s_st.crc_errors);
        if (out && nres < max_out) {
            out[nres].baud = baud;
            out[nres].bytes_rx = s_st.bytes_rx;
            out[nres].sentences = s_st.sentences;
            out[nres].crc_errors = s_st.crc_errors;
            out[nres].ubx_reply = ubx_new;
            out[nres].ok = false;
            nres++;
        }
    }
    if (found >= 0) {
        s_baud_idx = found;
        s_st.baud = BAUDS[found];
        return true;
    }
    /* No response: keep an explicit default (115200) with cleared state,
     * never pretend 38400 was detected. Can be retried with `gps scan`. */
    s_baud_idx = 0;
    apply_baud(BAUDS[0]);
    reset_counters();
    s_st.have_ver = false;
    s_st.ver[0] = 0;
    s_st.raw_n = 0;
    s_st.last_line[0] = 0;
    s_st.last_gga[0] = 0;
    ESP_LOGW(TAG, "GPS not found on any baud (tried %d/%d/%d/%d/%d/%d/%d/%d; kept %d baud, no response)",
             BAUDS[0], BAUDS[1], BAUDS[2], BAUDS[3], BAUDS[4], BAUDS[5], BAUDS[6], BAUDS[7],
             BAUDS[0]);
    return false;
}

bool gps_uart_set_baud(int baud) {
    if (s_st.source == 1) return false;
    int idx = -1;
    for (int i = 0; i < NBAUD; i++) if (BAUDS[i] == baud) { idx = i; break; }
    if (idx < 0) return false;
    s_baud_idx = idx;
    s_st.raw_n = 0;
    s_st.last_line[0] = 0;
    s_st.last_gga[0] = 0;
    s_ln = 0;
    s_ubx_state = 0;
    s_ubx_n = 0;
    apply_baud(baud);
    reset_counters();
    ubx_send(0x0A, 0x04, NULL, 0);   /* MON-VER poll */
    ESP_LOGI(TAG, "GPS baud set -> %d (manual)", baud);
    return true;
}

static void gps_sanitize_copy(char *dst, int cap, const char *src, int maxsrc) {
    if (!dst || cap <= 0) return;
    int k = 0;
    if (src) {
        for (int i = 0; src[i] && i < maxsrc && k < cap - 1; i++) {
            unsigned char c = (unsigned char)src[i];
            dst[k++] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
        }
    }
    dst[k] = 0;
}

void gps_dbg_status(char *out, int cap) {
    if (!out || cap <= 0) return;
    gps_state_t *g = &s_st;
    int64_t now = esp_timer_get_time();
    long long age_ms = -1;
    if (g->last_rx_us && (uint64_t)now >= g->last_rx_us)
        age_ms = (long long)(((uint64_t)now - g->last_rx_us) / 1000u);
    char ver[40], gga[64];
    gps_sanitize_copy(ver, sizeof ver, g->have_ver ? g->ver : "-", 32);
    gps_sanitize_copy(gga, sizeof gga, g->last_gga, 60);
    snprintf(out, (size_t)cap,
             "source=%s baud=%d bytes_rx=%lu sentences=%lu crc=%lu fix=%d sats=%d last_rx_age_ms=%lld have_ver=%d ver='%s' last_gga='%s' raw_n=%d",
             g->source == 1 ? "I2C" : "UART", g->baud,
             (unsigned long)g->bytes_rx, (unsigned long)g->sentences,
             (unsigned long)g->crc_errors, g->fix_type, g->sats_used,
             age_ms, g->have_ver ? 1 : 0, ver, gga, g->raw_n);
}

/* Move the module's UART1 (and the ESP UART) to 115200, with verification
 * (UBX MON-VER or CRC-valid NMEA within ~900 ms). Retries CFG-PRT once; on
 * failure restores the previous baud so the data stream is not lost. */
static bool gps_set_baud_115200(void) {
    if (s_st.baud == 115200) return true;
    int old_baud = s_st.baud;
    int old_idx = s_baud_idx;
    uint8_t prt[20] = {
        0x01, 0x00,                         /* portID = UART1, reserved0 */
        0x00, 0x00,                         /* txReady */
        0xD0, 0x08, 0x00, 0x00,             /* mode = 8N1 */
        0x00, 0xC2, 0x01, 0x00,             /* baudRate = 115200 */
        0x03, 0x00, 0x03, 0x00,             /* inProto = UBX|NMEA, outProto = UBX|NMEA */
        0x00, 0x00, 0x00, 0x00              /* flags, reserved5 */
    };
    for (int attempt = 0; attempt < 2; attempt++) {
        ubx_send(0x06, 0x00, prt, 20);
        vTaskDelay(pdMS_TO_TICKS(120));
        uart_set_baudrate(GPS_UART, 115200);
        uart_flush_input(GPS_UART);
        s_st.baud = 115200;
        for (int i = 0; i < NBAUD; i++) if (BAUDS[i] == 115200) s_baud_idx = i;
        uint32_t v0 = s_ver_seq;
        uint32_t s0 = s_st.sentences;
        s_ln = 0;
        s_ubx_state = 0;
        s_ubx_n = 0;
        ubx_send(0x0A, 0x04, NULL, 0);
        int64_t t0 = esp_timer_get_time();
        bool ubx_reply = false, verified = false;
        while (esp_timer_get_time() - t0 < 900000) {
            gps_poll();
            if (s_ver_seq != v0) { ubx_reply = true; verified = true; break; }
            if (s_st.sentences > s0) { verified = true; break; }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (verified) {
            ESP_LOGI(TAG, "baud -> 115200 (verified %s)", ubx_reply ? "UBX" : "NMEA");
            return true;
        }
        ESP_LOGW(TAG, "baud switch verify failed at 115200 (attempt %d)", attempt + 1);
        uart_set_baudrate(GPS_UART, old_baud);
        uart_flush_input(GPS_UART);
        s_st.baud = old_baud;
        s_baud_idx = old_idx;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_LOGW(TAG, "baud switch failed; keep %d", old_baud);
    return false;
}

void gps_set_rate(int hz) {
    if (!s_st.inited || s_st.source != 0) return;
    if (hz != 1 && hz != 5 && hz != 10 && hz != 25) hz = 1;

    if (!gps_scan_bauds(NULL, 0)) {
        ESP_LOGW(TAG, "GPS not found on any baud; no data on UART (kept %d baud)", s_st.baud);
        return;
    }
    if (!s_st.have_ver) {
        ESP_LOGW(TAG, "GPS NMEA ok @ %d baud but no UBX reply; keeping stream, cannot change rate", s_st.baud);
        return;
    }

    gps_set_baud_115200();   /* verified switch or keeps old baud on failure */

    s_rate_set = false;
    gps_set_nav_rate(hz);
    ubx_tp5_1pps();
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_LOGI(TAG, "GPS rate -> %d Hz (UART %d, TP %s)", hz, s_st.baud,
             PIN_GPS_TP >= 0 ? "1PPS on" : "off");
}
