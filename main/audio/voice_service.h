#pragma once

#include "esp_err.h"

esp_err_t voice_service_init(void);
esp_err_t voice_service_deinit(void);

/* Called by outbound dispatcher when agent returns a voice-channel response. */
esp_err_t voice_service_on_agent_response(const char *text);

/* CLI helpers */
int voice_service_test_mic_playback(void);
int voice_service_test_speaker_tone(void);

