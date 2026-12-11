#include "storage.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_littlefs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define STORAGE_ROOT "/tiny"
#define STORAGE_PARTITION "tinypc_fs"
enum { NAME_LIMIT = 48, PATH_CAPACITY = sizeof(STORAGE_ROOT) + NAME_LIMIT + 1 };

static StaticSemaphore_t lock_storage;
static SemaphoreHandle_t write_lock;

esp_err_t storage_mount(void)
{
    if (esp_littlefs_mounted(STORAGE_PARTITION)) {
        return ESP_OK;
    }
    const esp_vfs_littlefs_conf_t config = {
        .base_path = STORAGE_ROOT,
        .partition_label = STORAGE_PARTITION,
        .format_if_mount_failed = false,
    };
    write_lock = xSemaphoreCreateMutexStatic(&lock_storage);
    return esp_vfs_littlefs_register(&config);
}

esp_err_t storage_space(size_t *total, size_t *free_bytes)
{
    size_t used;
    esp_err_t result = esp_littlefs_info(STORAGE_PARTITION, total, &used);
    if (result == ESP_OK) {
        *free_bytes = used < *total ? *total - used : 0;
    }
    return result;
}

static esp_err_t file_path(char path[PATH_CAPACITY], const char *name)
{
    if (!name || !name[0] || name[0] == '.' || strnlen(name, NAME_LIMIT + 1) > NAME_LIMIT ||
        strpbrk(name, "/\\")) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(path, PATH_CAPACITY, STORAGE_ROOT "/%s", name);
    return esp_littlefs_mounted(STORAGE_PARTITION) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

FILE *storage_open(const char *name, const char *mode)
{
    char path[PATH_CAPACITY];
    return file_path(path, name) == ESP_OK ? fopen(path, mode) : NULL;
}

void storage_remove(const char *name)
{
    char path[PATH_CAPACITY];
    if (file_path(path, name) == ESP_OK) {
        unlink(path);
    }
}

esp_err_t storage_file_size(const char *name, size_t *size)
{
    char path[PATH_CAPACITY];
    esp_err_t result = file_path(path, name);
    if (result != ESP_OK || !size) {
        return result == ESP_OK ? ESP_ERR_INVALID_ARG : result;
    }
    struct stat info;
    if (stat(path, &info) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (!S_ISREG(info.st_mode)) {
        return ESP_ERR_INVALID_ARG;
    }
    *size = (size_t)info.st_size;
    return ESP_OK;
}

esp_err_t storage_read(const char *name, void *data, size_t capacity, size_t *size)
{
    char path[PATH_CAPACITY];
    esp_err_t result = file_path(path, name);
    if (result != ESP_OK || !size || (!data && capacity)) {
        return result == ESP_OK ? ESP_ERR_INVALID_ARG : result;
    }
    int file = open(path, O_RDONLY);
    if (file < 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    *size = 0;
    while (*size < capacity) {
        ssize_t count = read(file, (char *)data + *size, capacity - *size);
        if (count < 0) {
            result = ESP_FAIL;
            break;
        }
        if (count == 0) {
            break;
        }
        *size += (size_t)count;
    }
    if (result == ESP_OK && *size == capacity) {
        uint8_t extra;
        ssize_t count = read(file, &extra, sizeof(extra));
        if (count != 0) {
            result = count > 0 ? ESP_ERR_INVALID_SIZE : ESP_FAIL;
        }
    }
    close(file);
    return result;
}

esp_err_t storage_replace(const char *name, const void *data, size_t size)
{
    static const char temporary[] = STORAGE_ROOT "/.pending";
    char path[PATH_CAPACITY];
    esp_err_t result = file_path(path, name);
    if (result != ESP_OK || (!data && size)) {
        return result == ESP_OK ? ESP_ERR_INVALID_ARG : result;
    }

    xSemaphoreTake(write_lock, portMAX_DELAY);
    int file = open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (file < 0) {
        result = ESP_FAIL;
    } else {
        size_t offset = 0;
        while (offset < size) {
            ssize_t count = write(file, (const char *)data + offset, size - offset);
            if (count <= 0) {
                result = ESP_FAIL;
                break;
            }
            offset += (size_t)count;
        }
        if (result == ESP_OK && fsync(file) != 0) {
            result = ESP_FAIL;
        }
        if (close(file) != 0) {
            result = ESP_FAIL;
        }
        // LittleFS publishes the new name atomically. The old file survives a failed write.
        if (result == ESP_OK && rename(temporary, path) != 0) {
            result = ESP_FAIL;
        }
    }
    if (result != ESP_OK) {
        unlink(temporary);
    }
    xSemaphoreGive(write_lock);
    return result;
}
