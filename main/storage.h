#pragma once

#include <stddef.h>
#include <stdio.h>
#include "esp_err.h"

esp_err_t storage_mount(void);
esp_err_t storage_space(size_t *total, size_t *free_bytes);
esp_err_t storage_file_size(const char *name, size_t *size);

// Names are simple file names relative to the TinyPC filesystem root.
esp_err_t storage_read(const char *name, void *data, size_t capacity, size_t *size);
esp_err_t storage_replace(const char *name, const void *data, size_t size);
FILE *storage_open(const char *name, const char *mode);
void storage_remove(const char *name);
