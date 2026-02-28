#include "wg_manager.h"
#include "mimi_config.h"

#include <string.h>
#include <stdbool.h>
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "wireguard";

static char s_endpoint[128] = MIMI_SECRET_WG_ENDPOINT;
static char s_privkey[64]   = MIMI_SECRET_WG_PRIVKEY;
static char s_pubkey[64]    = MIMI_SECRET_WG_PUBKEY;
static char s_ip[32]        = MIMI_SECRET_WG_IP;
static bool s_enabled       = false;
static bool s_active        = false;

/* Hosts that are blocked in China and need tunneling */
static const char *TUNNEL_HOSTS[] = {
    "api.anthropic.com",
    "api.openai.com",
    "api.telegram.org",
    "www.google.com",
    "brave.com",
    NULL
};

/* Hosts that should always go direct (China-accessible) */
static const char *DIRECT_HOSTS[] = {
    "api.moonshot.ai",
    "api.xfyun.cn",
    "api.weixin.qq.com",
    NULL
};

bool wg_needs_tunnel(const char *hostname)
{
    if (!s_active) return false;

    /* Check direct hosts first */
    for (int i = 0; DIRECT_HOSTS[i]; i++) {
        if (strcmp(hostname, DIRECT_HOSTS[i]) == 0) return false;
    }

    /* Check tunnel hosts */
    for (int i = 0; TUNNEL_HOSTS[i]; i++) {
        if (strcmp(hostname, TUNNEL_HOSTS[i]) == 0) return true;
    }

    /* Default: direct for unknown hosts */
    return false;
}

bool wg_is_active(void)
{
    return s_active;
}

static void load_nvs_config(void)
{
    nvs_handle_t nvs;
    if (nvs_open("mimi", NVS_READONLY, &nvs) != ESP_OK) return;

    size_t len;
    char tmp[128];

    len = sizeof(tmp);
    if (nvs_get_str(nvs, MIMI_NVS_KEY_WG_ENDPOINT, tmp, &len) == ESP_OK && tmp[0]) {
        strncpy(s_endpoint, tmp, sizeof(s_endpoint) - 1);
    }
    len = sizeof(tmp);
    if (nvs_get_str(nvs, MIMI_NVS_KEY_WG_PRIVKEY, tmp, &len) == ESP_OK && tmp[0]) {
        strncpy(s_privkey, tmp, sizeof(s_privkey) - 1);
    }
    len = sizeof(tmp);
    if (nvs_get_str(nvs, MIMI_NVS_KEY_WG_PUBKEY, tmp, &len) == ESP_OK && tmp[0]) {
        strncpy(s_pubkey, tmp, sizeof(s_pubkey) - 1);
    }
    len = sizeof(tmp);
    if (nvs_get_str(nvs, MIMI_NVS_KEY_WG_IP, tmp, &len) == ESP_OK && tmp[0]) {
        strncpy(s_ip, tmp, sizeof(s_ip) - 1);
    }
    uint8_t en = 0;
    if (nvs_get_u8(nvs, MIMI_NVS_KEY_WG_ENABLED, &en) == ESP_OK) {
        s_enabled = (en != 0);
    }

    nvs_close(nvs);
}

esp_err_t wg_manager_init(void)
{
    load_nvs_config();

    if (!s_enabled) {
        ESP_LOGI(TAG, "WireGuard disabled");
        return ESP_OK;
    }

    if (s_endpoint[0] == '\0' || s_privkey[0] == '\0' || s_pubkey[0] == '\0') {
        ESP_LOGW(TAG, "WireGuard enabled but missing config (endpoint/privkey/pubkey)");
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "WireGuard config: endpoint=%s ip=%s", s_endpoint, s_ip);

    /*
     * TODO: Integrate with esp_wireguard component
     * 
     * When trombik/esp_wireguard is added to idf_component.yml:
     *
     * #include "esp_wireguard.h"
     * 
     * wireguard_config_t wg_cfg = {
     *     .private_key = s_privkey,
     *     .listen_port = 0,
     *     .fw_mark = 0,
     *     .public_key = s_pubkey,
     *     .preshared_key = NULL,
     *     .allowed_ip = "0.0.0.0",
     *     .allowed_ip_mask = "0.0.0.0",
     *     .endpoint = s_endpoint,
     *     .port = MIMI_WG_DEFAULT_PORT,
     *     .persistent_keepalive = 25,
     * };
     * 
     * wireguard_ctx_t ctx;
     * esp_wireguard_init(&wg_cfg, &ctx);
     * esp_wireguard_connect(&ctx);
     * s_active = true;
     */

    ESP_LOGW(TAG, "WireGuard: config loaded but esp_wireguard component not yet linked. "
                   "Add trombik/esp_wireguard to idf_component.yml to enable.");

    return ESP_OK;
}

/* NVS setters */
static esp_err_t wg_nvs_set_str(const char *key, const char *val)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("mimi", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_str(nvs, key, val);
    nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

esp_err_t wg_set_endpoint(const char *endpoint) {
    strncpy(s_endpoint, endpoint, sizeof(s_endpoint) - 1);
    return wg_nvs_set_str(MIMI_NVS_KEY_WG_ENDPOINT, endpoint);
}
esp_err_t wg_set_privkey(const char *privkey) {
    strncpy(s_privkey, privkey, sizeof(s_privkey) - 1);
    return wg_nvs_set_str(MIMI_NVS_KEY_WG_PRIVKEY, privkey);
}
esp_err_t wg_set_pubkey(const char *pubkey) {
    strncpy(s_pubkey, pubkey, sizeof(s_pubkey) - 1);
    return wg_nvs_set_str(MIMI_NVS_KEY_WG_PUBKEY, pubkey);
}
esp_err_t wg_set_ip(const char *ip) {
    strncpy(s_ip, ip, sizeof(s_ip) - 1);
    return wg_nvs_set_str(MIMI_NVS_KEY_WG_IP, ip);
}
esp_err_t wg_set_enabled(bool enabled) {
    s_enabled = enabled;
    nvs_handle_t nvs;
    if (nvs_open("mimi", NVS_READWRITE, &nvs) != ESP_OK) return ESP_FAIL;
    nvs_set_u8(nvs, MIMI_NVS_KEY_WG_ENABLED, enabled ? 1 : 0);
    nvs_commit(nvs);
    nvs_close(nvs);
    return ESP_OK;
}
