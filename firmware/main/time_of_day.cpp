/* SPDX-License-Identifier: Apache-2.0
 * Local time sync (SNTP + backend HTTP Date fallback) and daytime/nighttime slot classification. */
#include "time_of_day.h"

#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "sdkconfig.h"

static const char *TAG = "time_of_day";

namespace {

constexpr time_t kMinValidEpoch = 1700000000; /* 2023-11-14 UTC */

std::atomic<bool> s_sntp_started{false};
std::atomic<bool> s_sntp_synced{false};
std::atomic<bool> s_time_synced{false};

void log_current_local_time(const char *source)
{
    time_t now = time(nullptr);
    struct tm tm_loc = {};
    localtime_r(&now, &tm_loc);
    day_slot_config_t def_cfg;
    day_slot_config_defaults(&def_cfg);
    day_slot_t slot = time_of_day_classify(tm_loc.tm_hour, tm_loc.tm_min, &def_cfg);
    const day_slot_info_t *info = time_of_day_slot_info(slot);
    ESP_LOGI(TAG, "Time synced (%s): %04d-%02d-%02d %02d:%02d:%02d local -> slot=%s (%s)",
             source,
             tm_loc.tm_year + 1900, tm_loc.tm_mon + 1, tm_loc.tm_mday,
             tm_loc.tm_hour, tm_loc.tm_min, tm_loc.tm_sec,
             info->key, info->vn_label);
}

void on_sntp_sync(struct timeval *tv)
{
    if (tv && tv->tv_sec >= kMinValidEpoch) {
        s_sntp_synced.store(true);
        s_time_synced.store(true);
        log_current_local_time("SNTP");
    }
}

/* Howard Hinnant's civil-from-days inverse: UTC calendar date -> days since 1970-01-01. */
int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= (m <= 2) ? 1 : 0;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

int parse_month_abbr(const char *mon)
{
    static const char *kMonths[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    for (int i = 0; i < 12; i++) {
        if (strncasecmp(mon, kMonths[i], 3) == 0) return i + 1;
    }
    return 0;
}

const day_slot_info_t kSlotInfos[] = {
    /* DAY_SLOT_UNKNOWN */
    {
        .slot = DAY_SLOT_UNKNOWN,
        .key = "unknown",
        .vn_label = "Chưa rõ giờ",
        .headline = "Bé Thỏ Kể Chuyện",
        .sleep_subtitle = "Chạm vào Bé Thỏ để nghe truyện nhé",
        .idle_subtitle = "Chạm vào Bé Thỏ để nghe truyện nhé",
        .sleep_bunny_state = BUNNY_STATE_IDLE,
        .idle_bunny_state = BUNNY_STATE_IDLE,
        .is_sleeping_anim = false,
        .sleep_brightness = 36,
        .bg_hex = 0x1A1D3A,
        .ring_hex = 0xFFB47B,
    },
    /* DAY_SLOT_MORNING (05:00-10:59) */
    {
        .slot = DAY_SLOT_MORNING,
        .key = "morning",
        .vn_label = "Buổi sáng",
        .headline = "Chào buổi sáng!",
        .sleep_subtitle = "Chạm vào Bé Thỏ để nghe truyện nhé",
        .idle_subtitle = "Chạm vào Bé Thỏ để nghe truyện nhé",
        .sleep_bunny_state = BUNNY_STATE_MORNING,
        .idle_bunny_state = BUNNY_STATE_MORNING,
        .is_sleeping_anim = false,
        .sleep_brightness = 42,
        .bg_hex = 0x223056,
        .ring_hex = 0xFDBA74,
    },
    /* DAY_SLOT_NOON (11:00-13:59) */
    {
        .slot = DAY_SLOT_NOON,
        .key = "noon",
        .vn_label = "Buổi trưa",
        .headline = "Bé Thỏ nghỉ trưa một chút",
        .sleep_subtitle = "Chạm để nghe truyện nha",
        .idle_subtitle = "Chạm để nghe truyện nha",
        .sleep_bunny_state = BUNNY_STATE_NOON,
        .idle_bunny_state = BUNNY_STATE_NOON,
        .is_sleeping_anim = false,
        .sleep_brightness = 45,
        .bg_hex = 0x203C62,
        .ring_hex = 0xFEF08A,
    },
    /* DAY_SLOT_AFTERNOON (14:00-17:59) */
    {
        .slot = DAY_SLOT_AFTERNOON,
        .key = "afternoon",
        .vn_label = "Buổi chiều",
        .headline = "Bé Thỏ đang chờ bé",
        .sleep_subtitle = "Chạm để nghe truyện nhé",
        .idle_subtitle = "Chạm để nghe truyện nhé",
        .sleep_bunny_state = BUNNY_STATE_AFTERNOON,
        .idle_bunny_state = BUNNY_STATE_AFTERNOON,
        .is_sleeping_anim = false,
        .sleep_brightness = 42,
        .bg_hex = 0x26375C,
        .ring_hex = 0xFFB47B,
    },
    /* DAY_SLOT_EVENING (18:00-20:29) */
    {
        .slot = DAY_SLOT_EVENING,
        .key = "evening",
        .vn_label = "Buổi tối",
        .headline = "Buổi tối vui vẻ!",
        .sleep_subtitle = "Nghe một truyện trước khi ngủ nhé",
        .idle_subtitle = "Nghe một truyện trước khi ngủ nhé",
        .sleep_bunny_state = BUNNY_STATE_EVENING,
        .idle_bunny_state = BUNNY_STATE_EVENING,
        .is_sleeping_anim = false,
        .sleep_brightness = 28,
        .bg_hex = 0x292145,
        .ring_hex = 0xFDBA74,
    },
    /* DAY_SLOT_NIGHT (20:30-04:59) */
    {
        .slot = DAY_SLOT_NIGHT,
        .key = "night",
        .vn_label = "Ban đêm",
        .headline = "Chúc bé ngủ ngon",
        .sleep_subtitle = "Chạm để đánh thức Bé Thỏ",
        .idle_subtitle = "Nghe một truyện ru ngủ nhé",
        .sleep_bunny_state = BUNNY_STATE_SLEEP,
        .idle_bunny_state = BUNNY_STATE_IDLE,
        .is_sleeping_anim = true,
        .sleep_brightness = 12,
        .bg_hex = 0x1A1D3A,
        .ring_hex = 0x7DD3FC,
    },
};

} // namespace

void time_of_day_init(void)
{
    const char *tz = CONFIG_STORY_PAL_TZ[0] ? CONFIG_STORY_PAL_TZ : "ICT-7";
    setenv("TZ", tz, 1);
    tzset();
    ESP_LOGI(TAG, "Timezone initialized: TZ=%s", tz);
}

void time_of_day_start_sntp(void)
{
    if (s_sntp_started.exchange(true)) return;

    const char *primary = CONFIG_STORY_PAL_NTP_SERVER[0] ? CONFIG_STORY_PAL_NTP_SERVER : "pool.ntp.org";
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(primary);
#if CONFIG_LWIP_SNTP_MAX_SERVERS >= 2
    const char *secondary = CONFIG_STORY_PAL_NTP_SERVER_2[0] ? CONFIG_STORY_PAL_NTP_SERVER_2 : "time.google.com";
    if (secondary[0]) {
        cfg.num_of_servers = 2;
        cfg.servers[1] = secondary;
    }
#endif
    cfg.sync_cb = on_sntp_sync;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "SNTP started (primary=%s)", primary);
    } else {
        s_sntp_started.store(false);
        ESP_LOGW(TAG, "esp_netif_sntp_init failed: %s", esp_err_to_name(err));
    }
}

bool time_of_day_sync_from_http_date(const char *http_date)
{
    if (!http_date || !http_date[0]) return false;

    /* RFC 7231 IMF-fixdate: "Sun, 29 Nov 2026 04:32:58 GMT" */
    char wday[8] = {};
    char mon_str[8] = {};
    int day = 0, year = 0, hour = 0, min = 0, sec = 0;
    if (sscanf(http_date, "%7[^,], %d %7s %d %d:%d:%d",
               wday, &day, mon_str, &year, &hour, &min, &sec) != 7) {
        return false;
    }
    int month = parse_month_abbr(mon_str);
    if (year < 2024 || year > 2099 || month < 1 || month > 12 ||
        day < 1 || day > 31 || hour < 0 || hour > 23 ||
        min < 0 || min > 59 || sec < 0 || sec > 60) {
        return false;
    }

    int64_t days = days_from_civil(year, (unsigned)month, (unsigned)day);
    int64_t epoch = days * 86400LL + (int64_t)hour * 3600LL + (int64_t)min * 60LL + (int64_t)sec;
    if (epoch < (int64_t)kMinValidEpoch) return false;

    /* Prefer SNTP once SNTP has synced; otherwise apply backend HTTP Date immediately */
    if (!s_sntp_synced.load()) {
        struct timeval tv = {};
        tv.tv_sec = (time_t)epoch;
        tv.tv_usec = 0;
        if (settimeofday(&tv, nullptr) == 0) {
            bool first = !s_time_synced.exchange(true);
            if (first) {
                log_current_local_time("HTTP Date");
            }
        }
    }
    return true;
}

bool time_of_day_is_synced(void)
{
    if (!s_time_synced.load()) return false;
    return time(nullptr) >= kMinValidEpoch;
}

bool time_of_day_get_local_hm(int *hour_out, int *min_out)
{
    if (!time_of_day_is_synced()) return false;
    time_t now = time(nullptr);
    struct tm tm_loc = {};
    localtime_r(&now, &tm_loc);
    if (hour_out) *hour_out = tm_loc.tm_hour;
    if (min_out) *min_out = tm_loc.tm_min;
    return true;
}

int day_slot_parse_hhmm(const char *str)
{
    if (!str) return -1;
    int h = -1, m = -1;
    char extra = '\0';
    if (sscanf(str, "%d:%d%c", &h, &m, &extra) != 2) return -1;
    if (h < 0 || h > 23 || m < 0 || m > 59) return -1;
    return h * 60 + m;
}

bool day_slot_config_is_valid(const day_slot_config_t *cfg)
{
    if (!cfg) return false;
    return cfg->morning_min < cfg->noon_min &&
           cfg->noon_min < cfg->afternoon_min &&
           cfg->afternoon_min < cfg->evening_min &&
           cfg->evening_min < cfg->night_min &&
           cfg->night_min < 24 * 60;
}

void day_slot_config_defaults(day_slot_config_t *out)
{
    if (!out) return;
    int m = day_slot_parse_hhmm(CONFIG_STORY_PAL_SLOT_MORNING_START);
    int n = day_slot_parse_hhmm(CONFIG_STORY_PAL_SLOT_NOON_START);
    int a = day_slot_parse_hhmm(CONFIG_STORY_PAL_SLOT_AFTERNOON_START);
    int e = day_slot_parse_hhmm(CONFIG_STORY_PAL_SLOT_EVENING_START);
    int ni = day_slot_parse_hhmm(CONFIG_STORY_PAL_SLOT_NIGHT_START);

    day_slot_config_t cand = {
        .morning_min = (uint16_t)(m >= 0 ? m : 5 * 60),
        .noon_min = (uint16_t)(n >= 0 ? n : 11 * 60),
        .afternoon_min = (uint16_t)(a >= 0 ? a : 14 * 60),
        .evening_min = (uint16_t)(e >= 0 ? e : 18 * 60),
        .night_min = (uint16_t)(ni >= 0 ? ni : 20 * 60 + 30),
    };
    if (!day_slot_config_is_valid(&cand)) {
        cand = {
            .morning_min = 5 * 60,
            .noon_min = 11 * 60,
            .afternoon_min = 14 * 60,
            .evening_min = 18 * 60,
            .night_min = 20 * 60 + 30,
        };
    }
    *out = cand;
}

day_slot_t time_of_day_classify(int hour, int minute, const day_slot_config_t *cfg)
{
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return DAY_SLOT_UNKNOWN;
    day_slot_config_t effective;
    if (cfg && day_slot_config_is_valid(cfg)) {
        effective = *cfg;
    } else {
        day_slot_config_defaults(&effective);
    }

    int mins = hour * 60 + minute;
    if (mins >= (int)effective.morning_min && mins < (int)effective.noon_min) {
        return DAY_SLOT_MORNING;
    }
    if (mins >= (int)effective.noon_min && mins < (int)effective.afternoon_min) {
        return DAY_SLOT_NOON;
    }
    if (mins >= (int)effective.afternoon_min && mins < (int)effective.evening_min) {
        return DAY_SLOT_AFTERNOON;
    }
    if (mins >= (int)effective.evening_min && mins < (int)effective.night_min) {
        return DAY_SLOT_EVENING;
    }
    return DAY_SLOT_NIGHT;
}

day_slot_t time_of_day_current_slot(const day_slot_config_t *cfg, int *hour_out, int *min_out)
{
    int h = 0, m = 0;
    if (!time_of_day_get_local_hm(&h, &m)) {
        if (hour_out) *hour_out = -1;
        if (min_out) *min_out = -1;
        return DAY_SLOT_UNKNOWN;
    }
    if (hour_out) *hour_out = h;
    if (min_out) *min_out = m;
    return time_of_day_classify(h, m, cfg);
}

const day_slot_info_t *time_of_day_slot_info(day_slot_t slot)
{
    int idx = (int)slot;
    if (idx < 0 || idx >= (int)(sizeof(kSlotInfos) / sizeof(kSlotInfos[0]))) {
        idx = 0;
    }
    return &kSlotInfos[idx];
}
