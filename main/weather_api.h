#pragma once

#include <stdint.h>
#include <stdatomic.h>
#include <stdbool.h>

enum { WX_HOURS = 24, WX_DAYS = 7, WX_RESULTS = 5, WX_QUERY = 54 };
typedef struct {
    char name[49], region[40], country[4];
    int32_t lat, lon; // degrees times 10000
} wx_city_t;
typedef struct {
    int16_t value;
    uint8_t hour, minute, code, pop;
} wx_hour_t;
typedef struct {
    int16_t high, low;
    uint8_t month, day, code, pop;
} wx_day_t;
typedef struct {
    wx_city_t city;
    int64_t updated;
    int16_t temperature, feels;
    uint16_t wind;
    uint8_t humidity, code, daylight, hour, minute;
    wx_hour_t hours[WX_HOURS];
    wx_day_t days[WX_DAYS];
} wx_forecast_t;

bool wx_fetch(const wx_city_t *city, wx_forecast_t *out, const atomic_bool *cancel);
int wx_search(const char *query, bool korean, wx_city_t *out, const atomic_bool *cancel);
