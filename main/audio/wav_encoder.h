#pragma once

#include <stddef.h>
#include <stdint.h>

#define WAV_HEADER_SIZE 44

void wav_encoder_write_header(uint8_t *header,
                              uint32_t pcm_bytes,
                              uint16_t channels,
                              uint32_t sample_rate,
                              uint16_t bits_per_sample);

