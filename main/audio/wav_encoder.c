#include "audio/wav_encoder.h"

static void put_u16le(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xff);
    dst[1] = (uint8_t)((v >> 8) & 0xff);
}

static void put_u32le(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xff);
    dst[1] = (uint8_t)((v >> 8) & 0xff);
    dst[2] = (uint8_t)((v >> 16) & 0xff);
    dst[3] = (uint8_t)((v >> 24) & 0xff);
}

void wav_encoder_write_header(uint8_t *header,
                              uint32_t pcm_bytes,
                              uint16_t channels,
                              uint32_t sample_rate,
                              uint16_t bits_per_sample)
{
    const uint32_t byte_rate = sample_rate * channels * (bits_per_sample / 8);
    const uint16_t block_align = channels * (bits_per_sample / 8);
    const uint32_t riff_size = 36 + pcm_bytes;

    header[0] = 'R'; header[1] = 'I'; header[2] = 'F'; header[3] = 'F';
    put_u32le(&header[4], riff_size);
    header[8] = 'W'; header[9] = 'A'; header[10] = 'V'; header[11] = 'E';

    header[12] = 'f'; header[13] = 'm'; header[14] = 't'; header[15] = ' ';
    put_u32le(&header[16], 16);
    put_u16le(&header[20], 1);
    put_u16le(&header[22], channels);
    put_u32le(&header[24], sample_rate);
    put_u32le(&header[28], byte_rate);
    put_u16le(&header[32], block_align);
    put_u16le(&header[34], bits_per_sample);

    header[36] = 'd'; header[37] = 'a'; header[38] = 't'; header[39] = 'a';
    put_u32le(&header[40], pcm_bytes);
}

