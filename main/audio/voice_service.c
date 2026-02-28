#include "audio/voice_service.h"

#include "audio/audio_hal.h"
#include "audio/wav_encoder.h"
#include "mimi_config.h"
#include "bus/message_bus.h"
#include "telegram/telegram_bot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "voice";

#define VOICE_CHAT_ID_LOCAL      "voice_local"
#define STT_URL                  "https://api.moonshot.ai/v1/audio/transcriptions"
#define STT_MODEL                "whisper-1"
#define STT_TIMEOUT_MS           (120 * 1000)
#define VOICE_TASK_STACK         (12 * 1024)
#define VOICE_TASK_PRIO          5
#define VOICE_RESP_WAIT_MS       (120 * 1000)

typedef enum {
    VOICE_STATE_IDLE = 0,
    VOICE_STATE_RECORDING,
    VOICE_STATE_PROCESSING,
    VOICE_STATE_PLAYING,
} voice_state_t;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} http_buf_t;

static TaskHandle_t s_voice_task;
static QueueHandle_t s_voice_resp_q;
static volatile voice_state_t s_state = VOICE_STATE_IDLE;

static const char *state_str(voice_state_t s)
{
    switch (s) {
        case VOICE_STATE_IDLE: return "IDLE";
        case VOICE_STATE_RECORDING: return "RECORDING";
        case VOICE_STATE_PROCESSING: return "PROCESSING";
        case VOICE_STATE_PLAYING: return "PLAYING";
        default: return "?";
    }
}

static void set_state(voice_state_t st)
{
    s_state = st;
    ESP_LOGI(TAG, "state -> %s", state_str(st));
}

static bool button_pressed(void)
{
    return gpio_get_level(MIMI_PTT_GPIO) == 0;
}

static char *dup_nvs_llm_key_or_secret(void)
{
    nvs_handle_t nvs;
    char key[320] = {0};
    size_t len = sizeof(key);

    if (nvs_open(MIMI_NVS_LLM, NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_str(nvs, MIMI_NVS_KEY_API_KEY, key, &len) == ESP_OK && key[0] != '\0') {
            nvs_close(nvs);
            return strdup(key);
        }
        nvs_close(nvs);
    }

    if (MIMI_SECRET_API_KEY[0] != '\0') {
        return strdup(MIMI_SECRET_API_KEY);
    }
    return NULL;
}

static esp_err_t http_buf_init(http_buf_t *rb, size_t cap)
{
    rb->data = calloc(1, cap);
    if (!rb->data) return ESP_ERR_NO_MEM;
    rb->len = 0;
    rb->cap = cap;
    return ESP_OK;
}

static esp_err_t http_buf_append(http_buf_t *rb, const char *data, size_t len)
{
    if (rb->len + len + 1 > rb->cap) {
        size_t ncap = rb->cap * 2;
        while (ncap < rb->len + len + 1) {
            ncap *= 2;
        }
        char *tmp = realloc(rb->data, ncap);
        if (!tmp) return ESP_ERR_NO_MEM;
        rb->data = tmp;
        rb->cap = ncap;
    }

    memcpy(rb->data + rb->len, data, len);
    rb->len += len;
    rb->data[rb->len] = '\0';
    return ESP_OK;
}

static esp_err_t stt_http_evt(esp_http_client_event_t *evt)
{
    http_buf_t *rb = (http_buf_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA) {
        return http_buf_append(rb, (const char *)evt->data, evt->data_len);
    }
    return ESP_OK;
}

static size_t downsample_24k_to_16k(const int16_t *in, size_t in_samples, int16_t *out, size_t out_cap)
{
    size_t out_samples = 0;
    uint32_t phase = 0;

    for (size_t i = 0; i < in_samples; i++) {
        phase += 16000;
        if (phase >= 24000) {
            phase -= 24000;
            if (out_samples < out_cap) {
                out[out_samples++] = in[i];
            } else {
                break;
            }
        }
    }
    return out_samples;
}

static char *json_get_text_field(const char *json)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return NULL;

    cJSON *text = cJSON_GetObjectItem(root, "text");
    char *out = NULL;
    if (cJSON_IsString(text) && text->valuestring && text->valuestring[0]) {
        out = strdup(text->valuestring);
    }

    cJSON_Delete(root);
    return out;
}

static char *stt_transcribe_wav(const uint8_t *wav_data, size_t wav_len)
{
    char *api_key = dup_nvs_llm_key_or_secret();
    if (!api_key) {
        ESP_LOGW(TAG, "No API key for STT");
        return NULL;
    }

    char boundary[64];
    snprintf(boundary, sizeof(boundary), "----mimi-boundary-%lu", (unsigned long)esp_log_timestamp());

    char part1[256];
    int p1 = snprintf(part1, sizeof(part1),
                      "--%s\r\n"
                      "Content-Disposition: form-data; name=\"model\"\r\n\r\n"
                      STT_MODEL "\r\n"
                      "--%s\r\n"
                      "Content-Disposition: form-data; name=\"file\"; filename=\"mimi.wav\"\r\n"
                      "Content-Type: audio/wav\r\n\r\n",
                      boundary, boundary);
    if (p1 <= 0 || p1 >= (int)sizeof(part1)) {
        free(api_key);
        return NULL;
    }

    char part2[96];
    int p2 = snprintf(part2, sizeof(part2), "\r\n--%s--\r\n", boundary);
    if (p2 <= 0 || p2 >= (int)sizeof(part2)) {
        free(api_key);
        return NULL;
    }

    const size_t body_len = (size_t)p1 + wav_len + (size_t)p2;
    uint8_t *body = malloc(body_len);
    if (!body) {
        free(api_key);
        return NULL;
    }

    memcpy(body, part1, (size_t)p1);
    memcpy(body + p1, wav_data, wav_len);
    memcpy(body + p1 + wav_len, part2, (size_t)p2);

    http_buf_t rb;
    if (http_buf_init(&rb, 2048) != ESP_OK) {
        free(api_key);
        free(body);
        return NULL;
    }

    esp_http_client_config_t cfg = {
        .url = STT_URL,
        .event_handler = stt_http_evt,
        .user_data = &rb,
        .timeout_ms = STT_TIMEOUT_MS,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        free(api_key);
        free(body);
        free(rb.data);
        return NULL;
    }

    char auth[384];
    snprintf(auth, sizeof(auth), "Bearer %s", api_key);

    char content_type[128];
    snprintf(content_type, sizeof(content_type), "multipart/form-data; boundary=%s", boundary);

    esp_http_client_set_method(cli, HTTP_METHOD_POST);
    esp_http_client_set_header(cli, "Authorization", auth);
    esp_http_client_set_header(cli, "Content-Type", content_type);
    esp_http_client_set_post_field(cli, (const char *)body, (int)body_len);

    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);

    free(api_key);
    free(body);

    if (err != ESP_OK || status < 200 || status >= 300) {
        ESP_LOGE(TAG, "STT HTTP failed err=%s status=%d body=%.160s",
                 esp_err_to_name(err), status, rb.data ? rb.data : "");
        free(rb.data);
        return NULL;
    }

    char *text = json_get_text_field(rb.data);
    if (!text) {
        ESP_LOGW(TAG, "STT response has no text field: %.160s", rb.data);
    }
    free(rb.data);
    return text;
}

static char *first_allow_chat_id_dup(void)
{
    if (MIMI_SECRET_TG_ALLOW_FROM[0] == '\0') {
        return NULL;
    }

    const char *src = MIMI_SECRET_TG_ALLOW_FROM;
    while (*src == ' ' || *src == ',') {
        src++;
    }
    if (!*src) return NULL;

    const char *end = src;
    while (*end && *end != ',') {
        end++;
    }

    size_t n = (size_t)(end - src);
    if (n == 0 || n > 31) {
        return NULL;
    }

    char *out = calloc(1, n + 1);
    if (!out) {
        return NULL;
    }
    memcpy(out, src, n);
    return out;
}

static void route_stt_text_to_agent(const char *text)
{
    mimi_msg_t in = {0};
    strncpy(in.channel, MIMI_CHAN_VOICE, sizeof(in.channel) - 1);
    strncpy(in.chat_id, VOICE_CHAT_ID_LOCAL, sizeof(in.chat_id) - 1);
    in.content = strdup(text);
    if (!in.content) {
        return;
    }

    if (message_bus_push_inbound(&in) != ESP_OK) {
        ESP_LOGW(TAG, "Voice inbound queue full");
        free(in.content);
    }
}

static void voice_task(void *arg)
{
    const size_t max_pcm_bytes = (size_t)MIMI_AUDIO_RECORD_MAX_SEC * MIMI_AUDIO_SAMPLE_RATE * 2;
    const size_t io_chunk = 960;

    while (1) {
        if (!button_pressed()) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        set_state(VOICE_STATE_RECORDING);
        uint8_t *pcm24 = malloc(max_pcm_bytes);
        if (!pcm24) {
            ESP_LOGE(TAG, "No memory for recording buffer");
            set_state(VOICE_STATE_IDLE);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        size_t got = 0;
        while (button_pressed() && got < max_pcm_bytes) {
            size_t rd = 0;
            size_t room = max_pcm_bytes - got;
            size_t ask = room > io_chunk ? io_chunk : room;
            if (audio_hal_read_mic(pcm24 + got, ask, &rd) == ESP_OK && rd > 0) {
                got += rd;
            } else {
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        }

        ESP_LOGI(TAG, "Recorded %u bytes", (unsigned)got);

        if (got < (MIMI_AUDIO_SAMPLE_RATE * 2 / 2)) {
            free(pcm24);
            set_state(VOICE_STATE_IDLE);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        set_state(VOICE_STATE_PROCESSING);

        const int16_t *in_s16 = (const int16_t *)pcm24;
        size_t in_samples = got / sizeof(int16_t);

        size_t out_max_samples = (in_samples * 16000U) / 24000U + 8;
        int16_t *pcm16k = malloc(out_max_samples * sizeof(int16_t));
        if (!pcm16k) {
            free(pcm24);
            set_state(VOICE_STATE_IDLE);
            continue;
        }

        size_t out_samples = downsample_24k_to_16k(in_s16, in_samples, pcm16k, out_max_samples);
        size_t out_bytes = out_samples * sizeof(int16_t);

        uint8_t *wav = malloc(WAV_HEADER_SIZE + out_bytes);
        if (!wav) {
            free(pcm16k);
            free(pcm24);
            set_state(VOICE_STATE_IDLE);
            continue;
        }

        wav_encoder_write_header(wav, (uint32_t)out_bytes, 1, 16000, 16);
        memcpy(wav + WAV_HEADER_SIZE, pcm16k, out_bytes);

        char *stt_text = stt_transcribe_wav(wav, WAV_HEADER_SIZE + out_bytes);

        free(wav);
        free(pcm16k);
        free(pcm24);

        if (!stt_text || !stt_text[0]) {
            ESP_LOGW(TAG, "STT empty");
            free(stt_text);
            set_state(VOICE_STATE_IDLE);
            continue;
        }

        ESP_LOGI(TAG, "STT: %s", stt_text);
        route_stt_text_to_agent(stt_text);

        char *agent_text = NULL;
        if (xQueueReceive(s_voice_resp_q, &agent_text, pdMS_TO_TICKS(VOICE_RESP_WAIT_MS)) == pdTRUE && agent_text) {
            set_state(VOICE_STATE_PLAYING);
            ESP_LOGI(TAG, "Voice reply: %s", agent_text);

            /* MVP: No TTS playback yet. Show text via logs and forward to Telegram. */
            char *chat_id = first_allow_chat_id_dup();
            if (chat_id) {
                esp_err_t tg_err = telegram_send_message(chat_id, agent_text);
                if (tg_err != ESP_OK) {
                    ESP_LOGW(TAG, "Telegram mirror failed: %s", esp_err_to_name(tg_err));
                }
                free(chat_id);
            }
            free(agent_text);
        } else {
            ESP_LOGW(TAG, "No agent response for voice input");
        }

        free(stt_text);
        set_state(VOICE_STATE_IDLE);
        vTaskDelay(pdMS_TO_TICKS(120));
    }
}

esp_err_t voice_service_init(void)
{
    if (s_voice_task) {
        return ESP_OK;
    }

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << MIMI_PTT_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "PTT gpio config failed");

    s_voice_resp_q = xQueueCreate(2, sizeof(char *));
    if (!s_voice_resp_q) {
        return ESP_ERR_NO_MEM;
    }

    BaseType_t ok = xTaskCreatePinnedToCore(
        voice_task,
        "voice_task",
        VOICE_TASK_STACK,
        NULL,
        VOICE_TASK_PRIO,
        &s_voice_task,
        1);

    if (ok != pdPASS) {
        vQueueDelete(s_voice_resp_q);
        s_voice_resp_q = NULL;
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Voice service started (PTT GPIO=%d)", (int)MIMI_PTT_GPIO);
    return ESP_OK;
}

esp_err_t voice_service_deinit(void)
{
    if (s_voice_task) {
        vTaskDelete(s_voice_task);
        s_voice_task = NULL;
    }

    if (s_voice_resp_q) {
        char *pending = NULL;
        while (xQueueReceive(s_voice_resp_q, &pending, 0) == pdTRUE) {
            free(pending);
        }
        vQueueDelete(s_voice_resp_q);
        s_voice_resp_q = NULL;
    }

    set_state(VOICE_STATE_IDLE);
    return ESP_OK;
}

esp_err_t voice_service_on_agent_response(const char *text)
{
    if (!s_voice_resp_q || !text) {
        return ESP_ERR_INVALID_STATE;
    }

    char *dup = strdup(text);
    if (!dup) {
        return ESP_ERR_NO_MEM;
    }

    if (xQueueSend(s_voice_resp_q, &dup, 0) != pdTRUE) {
        free(dup);
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

int voice_service_test_mic_playback(void)
{
    if (audio_hal_enable_speaker(false) != ESP_OK) {
        printf("audio not ready\n");
        return 1;
    }

    const size_t bytes = 3U * MIMI_AUDIO_SAMPLE_RATE * 2U;
    uint8_t *pcm = malloc(bytes);
    if (!pcm) {
        printf("OOM\n");
        return 1;
    }

    memset(pcm, 0, bytes);
    size_t got = 0;
    while (got < bytes) {
        size_t rd = 0;
        size_t ask = (bytes - got) > 1024 ? 1024 : (bytes - got);
        if (audio_hal_read_mic(pcm + got, ask, &rd) == ESP_OK && rd > 0) {
            got += rd;
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    audio_hal_enable_speaker(true);
    size_t sent = 0;
    while (sent < got) {
        size_t wr = 0;
        size_t ask = (got - sent) > 1024 ? 1024 : (got - sent);
        if (audio_hal_write_speaker(pcm + sent, ask, &wr) == ESP_OK && wr > 0) {
            sent += wr;
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    audio_hal_enable_speaker(false);

    free(pcm);
    printf("voice_test_mic done (recorded %u bytes)\n", (unsigned)got);
    return 0;
}

int voice_service_test_speaker_tone(void)
{
    if (audio_hal_enable_speaker(false) != ESP_OK) {
        printf("audio not ready\n");
        return 1;
    }

    const int sample_rate = MIMI_AUDIO_SAMPLE_RATE;
    const int duration_ms = 1200;
    const int freq_hz = 660;
    const int total_samples = (sample_rate * duration_ms) / 1000;

    int16_t frame[240];
    int produced = 0;

    audio_hal_enable_speaker(true);

    while (produced < total_samples) {
        int n = total_samples - produced;
        if (n > (int)(sizeof(frame) / sizeof(frame[0]))) {
            n = sizeof(frame) / sizeof(frame[0]);
        }

        for (int i = 0; i < n; i++) {
            float t = (float)(produced + i) / (float)sample_rate;
            float v = sinf(2.0f * 3.1415926f * (float)freq_hz * t);
            frame[i] = (int16_t)(v * 7000.0f);
        }

        size_t wr = 0;
        audio_hal_write_speaker(frame, (size_t)n * sizeof(int16_t), &wr);
        produced += n;
    }

    audio_hal_enable_speaker(false);
    printf("voice_test_speaker done\n");
    return 0;
}
