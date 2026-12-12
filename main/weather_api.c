#include "weather_api.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "web_fetch.h"
#include "utf8.h"

enum { JSON_LIMIT = 6144 };
#define field cJSON_GetObjectItemCaseSensitive

// TLS and its record buffers are released before cJSON builds the tree.
static cJSON *download(const char *url, const atomic_bool *cancel)
{
    char *body = malloc(JSON_LIMIT);
    if (!body) return NULL;
    cJSON *root = NULL;
    if (web_fetch_json(url, body, JSON_LIMIT, cancel)) {
        // A forecast needs three levels. Bound recursion on the small worker stack.
        bool quoted = false;
        int depth = 0;
        for (const char *p = body; *p; ++p) {
            if (quoted && *p == '\\' && p[1]) ++p;
            else if (*p == '"') quoted = !quoted;
            else if (!quoted && (*p == '[' || *p == '{')) {
                if (++depth > 6) goto done;
            } else if (!quoted && (*p == ']' || *p == '}') && --depth < 0) goto done;
        }
        if (!atomic_load(cancel)) root = cJSON_ParseWithOpts(body, NULL, true);
    }
done:
    free(body);
    return root;
}

static bool number(cJSON *item, int min, int max)
{
    return cJSON_IsNumber(item) && item->valuedouble >= min && item->valuedouble <= max;
}

static bool parse_forecast(cJSON *root, wx_forecast_t *out)
{
    cJSON *now = field(root, "current"), *offset = field(root, "utc_offset_seconds");
    cJSON *temp = field(now, "temperature_2m"), *feels = field(now, "apparent_temperature");
    cJSON *rh = field(now, "relative_humidity_2m"), *wind = field(now, "wind_speed_10m");
    cJSON *code = field(now, "weather_code"), *day = field(now, "is_day");
    if (!number(offset, -43200, 50400) || !number(temp, -110, 70) || !number(feels, -150, 130) ||
        !number(rh, 0, 100) || !number(wind, 0, 500) || !number(code, 0, 99) || !number(day, 0, 1))
        return false;
    out->temperature = lround(temp->valuedouble);
    out->feels = lround(feels->valuedouble);
    out->humidity = rh->valueint;
    out->wind = lround(wind->valuedouble);
    out->code = code->valueint;
    out->daylight = day->valueint;
    out->updated = time(NULL);
    time_t local = out->updated + offset->valueint;
    struct tm tm;
    if (!gmtime_r(&local, &tm)) return false;
    out->hour = tm.tm_hour;
    out->minute = tm.tm_min;
    for (int daily = 0; daily <= 1; daily++) {
        cJSON *group = field(root, daily ? "daily" : "hourly");
        cJSON *times = field(group, "time"), *codes = field(group, "weather_code");
        cJSON *temps = field(group, daily ? "temperature_2m_max" : "temperature_2m");
        cJSON *lows = field(group, "temperature_2m_min");
        cJSON *pops = field(group, daily ? "precipitation_probability_max" : "precipitation_probability");
        int count = daily ? WX_DAYS : WX_HOURS;
        for (int i = 0; i < count; i++) {
            const char *stamp = cJSON_GetStringValue(cJSON_GetArrayItem(times, i));
            cJSON *c = cJSON_GetArrayItem(codes, i), *t = cJSON_GetArrayItem(temps, i);
            cJSON *p = cJSON_GetArrayItem(pops, i);
            if (!stamp || !number(c, 0, 99) || !number(t, -110, 70) ||
                (!number(p, 0, 100) && !cJSON_IsNull(p))) return false;
            int a, b;
            uint8_t pop = cJSON_IsNull(p) ? 255 : p->valueint;
            if (daily) {
                cJSON *low = cJSON_GetArrayItem(lows, i);
                if (!number(low, -110, 70) || strlen(stamp) != 10 ||
                    sscanf(stamp+5, "%2d-%2d", &a, &b) != 2 || a < 1 || a > 12 || b < 1 || b > 31)
                    return false;
                out->days[i] = (wx_day_t){lround(t->valuedouble), lround(low->valuedouble), a, b, c->valueint, pop};
            } else {
                if (strlen(stamp) != 16 || sscanf(stamp+11, "%2d:%2d", &a, &b) != 2 ||
                    a < 0 || a > 23 || b < 0 || b > 59) return false;
                out->hours[i] = (wx_hour_t){lround(t->valuedouble), a, b, c->valueint, pop};
            }
        }
    }
    return true;
}

bool wx_fetch(const wx_city_t *city, wx_forecast_t *out, const atomic_bool *cancel)
{
    char url[WEB_API_URL_LIMIT+1];
    int n = snprintf(url, sizeof url,
        "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&timezone=auto"
        "&forecast_hours=24&forecast_days=7"
        "&current=temperature_2m,apparent_temperature,relative_humidity_2m,wind_speed_10m,weather_code,is_day"
        "&hourly=temperature_2m,weather_code,precipitation_probability"
        "&daily=temperature_2m_min,temperature_2m_max,weather_code,precipitation_probability_max",
        city->lat / 10000.0, city->lon / 10000.0);
    if (n < 0 || (size_t)n >= sizeof url) return false;
    cJSON *root = download(url, cancel);
    bool ok = root && parse_forecast(root, out);
    if (ok) out->city = *city;
    cJSON_Delete(root);
    return ok;
}

static void copy_label(char *out, size_t size, const char *src)
{
    if (!src) return;
    const char *end = src;
    while (*end) {
        const char *next = end;
        uint32_t code = utf8_next(&next);
        if (code < 32 || code == 0xfffd || (size_t)(next-src) >= size) break;
        end = next;
    }
    memcpy(out, src, end-src);
    out[end-src] = 0;
}

int wx_search(const char *query, bool korean, wx_city_t *out, const atomic_bool *cancel)
{
    char url[WEB_URL_LIMIT+1];
    const char *prefix = korean ? "https://geocoding-api.open-meteo.com/v1/search?count=5&language=ko&name=" :
                                  "https://geocoding-api.open-meteo.com/v1/search?count=5&language=en&name=";
    if (!web_query_url(prefix, query, url)) return -1;
    cJSON *root = download(url, cancel);
    if (!root) return -1;
    cJSON *list = field(root, "results"), *entry;
    int count = 0;
    cJSON_ArrayForEach(entry, list) {
        cJSON *lat = field(entry, "latitude"), *lon = field(entry, "longitude");
        if (!number(lat, -90, 90) || !number(lon, -180, 180)) continue;
        wx_city_t city = {.lat = lround(lat->valuedouble*10000), .lon = lround(lon->valuedouble*10000)};
        copy_label(city.name, sizeof city.name, cJSON_GetStringValue(field(entry, "name")));
        copy_label(city.region, sizeof city.region, cJSON_GetStringValue(field(entry, "admin1")));
        copy_label(city.country, sizeof city.country, cJSON_GetStringValue(field(entry, "country_code")));
        if (city.name[0]) out[count++] = city;
        if (count == WX_RESULTS) break;
    }
    cJSON_Delete(root);
    return count;
}
