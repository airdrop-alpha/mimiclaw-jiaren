#pragma once

#include "esp_err.h"
#include <stdbool.h>

/**
 * Initialize WireGuard from NVS/build-time config.
 * Call after WiFi is connected. If no config found, silently skips.
 */
esp_err_t wg_manager_init(void);

/**
 * Check if WireGuard tunnel is active.
 */
bool wg_is_active(void);

/**
 * Check if a hostname should go through WireGuard (blocked in China).
 * Returns true if the host needs tunneling.
 */
bool wg_needs_tunnel(const char *hostname);

/**
 * Save WireGuard config to NVS.
 */
esp_err_t wg_set_endpoint(const char *endpoint);
esp_err_t wg_set_privkey(const char *privkey);
esp_err_t wg_set_pubkey(const char *pubkey);
esp_err_t wg_set_ip(const char *ip);
esp_err_t wg_set_enabled(bool enabled);
