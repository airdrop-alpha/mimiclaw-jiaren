#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t audio_hal_init(void);
esp_err_t audio_hal_deinit(void);

esp_err_t audio_hal_read_mic(void *buf, size_t len, size_t *bytes_read);
esp_err_t audio_hal_write_speaker(const void *buf, size_t len, size_t *bytes_written);

esp_err_t audio_hal_set_volume(uint8_t vol_percent);
esp_err_t audio_hal_enable_speaker(bool enable);

