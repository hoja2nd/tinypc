#include "quickdraw_rank.h"

#include "sdkconfig.h"
#include "storage.h"

enum { RECORD_VERSION = 2 };

const duel_opponent_t duel_opponents[] = {
    {"풋내기", 369, 310, 620}, {"떠돌이", 360, 185, 390}, {"베테랑", 210, 115, 265},
    {"검은 종지기", 30, 108, 178}, {"황혼의 장미", 20, 74, 135},
    {"모래의 유령", 10, 53, 102}, {"찰나의 무법자", 1, 1, 1},
};

unsigned duel_opponent_at(unsigned slot)
{
    for (unsigned index = 0; index < DUEL_OPPONENTS - 1; ++index) {
        if (slot < duel_opponents[index].slots) {
            return index;
        }
        slot -= duel_opponents[index].slots;
    }
    return DUEL_OPPONENTS - 1;
}

unsigned duel_rank_at(uint32_t streak)
{
    static const uint32_t thresholds[] = {5, 15, 30, 60, 100};
    unsigned index = 0;
    while (index < sizeof(thresholds) / sizeof(thresholds[0]) && streak >= thresholds[index]) {
        ++index;
    }
    return index;
}

const char *duel_rank_name(unsigned level)
{
    static const char *const names[] = {"풋내기", "떠돌이", "베테랑", "명사수", "결투의 달인", "전설"};
    return names[level];
}

bool duel_shot_wins(int64_t reaction_us, int64_t rival_us)
{
    return reaction_us >= 0 && reaction_us < rival_us;
}

void duel_record_start(duel_record_t *record, unsigned opponent)
{
    if (opponent >= DUEL_RARE_FIRST) {
        record->discovered |= 1u << opponent;
    }
    record->pending = 1;
}

void duel_record_finish(duel_record_t *record, bool won)
{
    if (!record->pending) {
        return;
    }
    if (won) {
        if (record->streak < UINT32_MAX) {
            ++record->streak;
        }
        if (record->wins < UINT32_MAX) {
            ++record->wins;
        }
        if (record->streak > record->best) {
            record->best = record->streak;
        }
    } else {
        record->streak = 0;
    }
    record->pending = 0;
}

void duel_record_reaction(duel_record_t *record, int64_t reaction_us)
{
    if (reaction_us >= 0 && reaction_us < UINT32_MAX) {
        uint32_t encoded = (uint32_t)reaction_us + 1;
        if (!record->fastest_plus_one || encoded < record->fastest_plus_one) {
            record->fastest_plus_one = encoded;
        }
    }
}

esp_err_t duel_record_load(duel_record_t *record, const char *file)
{
    duel_record_t saved = {0};
    size_t size;
    esp_err_t result = storage_read(file, &saved, sizeof(saved), &size);
    if (result == ESP_ERR_NOT_FOUND) {
        *record = (duel_record_t){.version = RECORD_VERSION};
        return ESP_OK;
    }
    if (result != ESP_OK) {
        return result;
    }
    const uint32_t rare = ((1u << DUEL_OPPONENTS) - 1) ^ ((1u << DUEL_RARE_FIRST) - 1);
    bool legacy = size == offsetof(duel_record_t, fastest_plus_one) && saved.version == 1;
    bool current = size == sizeof(saved) && saved.version == RECORD_VERSION;
    if ((!legacy && !current) || saved.pending > 1 || saved.streak > saved.best ||
        saved.best > saved.wins || (saved.discovered & ~rare)) {
        return ESP_ERR_INVALID_STATE;
    }
    saved.version = RECORD_VERSION;
    *record = saved;
    return ESP_OK;
}

esp_err_t duel_record_save(const duel_record_t *record, const char *file)
{
    return storage_replace(file, record, sizeof(*record));
}

#if CONFIG_TINYPC_PLATFORM_TESTS
#include <assert.h>
#include "esp_log.h"

void quickdraw_rank_test(void)
{
    static const char *const file = "quickdraw-rank-test.v1";
    unsigned counts[DUEL_OPPONENTS] = {0};
    for (unsigned slot = 0; slot < DUEL_ROLL_SLOTS; ++slot) {
        ++counts[duel_opponent_at(slot)];
    }
    static const unsigned expected[] = {369, 360, 210, 30, 20, 10, 1};
    for (unsigned index = 0; index < DUEL_OPPONENTS; ++index) {
        assert(counts[index] == expected[index]);
    }
    duel_record_t record;
    ESP_ERROR_CHECK(duel_record_load(&record, file));
    if (record.best == 100) {
        assert(record.streak == 100 && record.wins == 101 && record.discovered == (1u << 6) && !record.pending);
        ESP_LOGI("quickdraw-test", "RANK_REBOOT_PERSISTED_PASS");
    }
    record = (duel_record_t){.version = RECORD_VERSION, .streak = 1, .best = 1, .wins = 1};
    unsigned outlaw = duel_opponent_at(999);
    assert(outlaw == 6 && duel_opponents[outlaw].first_ms == 1);
    duel_record_start(&record, outlaw);
    ESP_ERROR_CHECK(duel_record_save(&record, file));
    ESP_ERROR_CHECK(duel_record_load(&record, file));
    assert(record.pending && record.discovered == (1u << outlaw));
    assert(!duel_shot_wins(-1, 1000) && !duel_shot_wins(1000, 1000));
    duel_record_finish(&record, false);
    assert(record.streak == 0 && record.best == 1 && record.wins == 1 && record.discovered == (1u << outlaw));
    ESP_LOGI("quickdraw-test", "FORCED_OUTLAW_LOSS_CATALOG_PASS");
    record.streak = record.best = 99;
    record.wins = 100;
    assert(duel_rank_at(record.streak) == 4 && duel_shot_wins(999, 1000));
    duel_record_start(&record, 0);
    duel_record_finish(&record, true);
    assert(duel_rank_at(record.streak) == 5 && record.wins == 101);
    ESP_ERROR_CHECK(duel_record_save(&record, file));
    ESP_LOGI("quickdraw-test", "RANK_99_TO_100_PASS");

    static const char legacy[] = "quickdraw-speed-test.v1";
    record.version = 1;
    ESP_ERROR_CHECK(storage_replace(legacy, &record, offsetof(duel_record_t, fastest_plus_one)));
    ESP_ERROR_CHECK(duel_record_load(&record, legacy));
    assert(record.version == RECORD_VERSION && record.best == 100 && !record.fastest_plus_one);
    duel_record_reaction(&record, -1);
    assert(!record.fastest_plus_one);
    duel_record_reaction(&record, 165321);
    duel_record_reaction(&record, 180000);
    duel_record_reaction(&record, 154000);
    assert(record.fastest_plus_one == 154001);
    ESP_ERROR_CHECK(duel_record_save(&record, legacy));
    ESP_ERROR_CHECK(duel_record_load(&record, legacy));
    assert(record.fastest_plus_one == 154001 && record.best == 100);
    ESP_LOGI("quickdraw-test", "FASTEST_REACTION_AND_MIGRATION_PASS");
}
#endif
