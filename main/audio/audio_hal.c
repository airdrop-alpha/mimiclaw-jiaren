#include "audio/audio_hal.h"
#include "mimi_config.h"

#include <string.h>
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "audio_hal";

#define PCA9557_ADDR_7BIT      0x19
#define PCA9557_REG_OUT_PORT   0x01
#define PCA9557_REG_CFG        0x03

#define ES8311_ADDR_7BIT       0x18
#define ES7210_ADDR_7BIT       (0x82 >> 1)

static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_pca9557_dev;
static i2c_master_dev_handle_t s_es8311_dev;
static i2c_master_dev_handle_t s_es7210_dev;

static i2s_chan_handle_t s_i2s_tx;
static i2s_chan_handle_t s_i2s_rx;

static bool s_inited;
static uint8_t s_pca_out_state = 0x03;

static esp_err_t i2c_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    uint8_t data[2] = {reg, val};
    return i2c_master_transmit(dev, data, sizeof(data), -1);
}

static esp_err_t i2c_read_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *val)
{
    esp_err_t err = i2c_master_transmit_receive(dev, &reg, 1, val, 1, -1);
    return err;
}

static esp_err_t pca9557_init(void)
{
    esp_err_t err;

    err = i2c_write_reg(s_pca9557_dev, PCA9557_REG_OUT_PORT, s_pca_out_state);
    if (err != ESP_OK) return err;

    /* Bits [2:0] output, others input. */
    err = i2c_write_reg(s_pca9557_dev, PCA9557_REG_CFG, 0xf8);
    if (err != ESP_OK) return err;

    return ESP_OK;
}

static esp_err_t pca9557_set_bit(uint8_t bit, bool level)
{
    uint8_t out = 0;
    esp_err_t err = i2c_read_reg(s_pca9557_dev, PCA9557_REG_OUT_PORT, &out);
    if (err != ESP_OK) {
        out = s_pca_out_state;
    }

    if (level) {
        out |= (uint8_t)(1U << bit);
    } else {
        out &= (uint8_t)~(1U << bit);
    }

    err = i2c_write_reg(s_pca9557_dev, PCA9557_REG_OUT_PORT, out);
    if (err == ESP_OK) {
        s_pca_out_state = out;
    }
    return err;
}

static esp_err_t es7210_minimal_init(void)
{
    /* Minimal bring-up for ES7210 ADC. */
    esp_err_t err = ESP_OK;
    err |= i2c_write_reg(s_es7210_dev, 0x00, 0xff);
    err |= i2c_write_reg(s_es7210_dev, 0x00, 0x32);
    err |= i2c_write_reg(s_es7210_dev, 0x06, 0x00);
    err |= i2c_write_reg(s_es7210_dev, 0x07, 0x20);
    err |= i2c_write_reg(s_es7210_dev, 0x09, 0x30);
    err |= i2c_write_reg(s_es7210_dev, 0x20, 0x1a);
    err |= i2c_write_reg(s_es7210_dev, 0x21, 0x1a);
    err |= i2c_write_reg(s_es7210_dev, 0x22, 0x1a);
    err |= i2c_write_reg(s_es7210_dev, 0x23, 0x1a);
    return (err == ESP_OK) ? ESP_OK : ESP_FAIL;
}

static esp_err_t es8311_minimal_init(void)
{
    /* Minimal DAC path bring-up. */
    esp_err_t err = ESP_OK;
    err |= i2c_write_reg(s_es8311_dev, 0x00, 0x3f);
    err |= i2c_write_reg(s_es8311_dev, 0x01, 0x30);
    err |= i2c_write_reg(s_es8311_dev, 0x0d, 0x01);
    err |= i2c_write_reg(s_es8311_dev, 0x12, 0x30);
    err |= i2c_write_reg(s_es8311_dev, 0x14, 0x10);
    err |= i2c_write_reg(s_es8311_dev, 0x32, 0x88);
    return (err == ESP_OK) ? ESP_OK : ESP_FAIL;
}

static esp_err_t audio_hal_i2c_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = MIMI_I2C_SDA,
        .scl_io_num = MIMI_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {
            .enable_internal_pullup = 1,
        },
    };

    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_i2c_bus), TAG, "i2c bus init failed");

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .scl_speed_hz = MIMI_I2C_FREQ,
    };

    dev_cfg.device_address = PCA9557_ADDR_7BIT;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_pca9557_dev), TAG, "pca9557 add failed");

    dev_cfg.device_address = ES8311_ADDR_7BIT;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_es8311_dev), TAG, "es8311 add failed");

    dev_cfg.device_address = ES7210_ADDR_7BIT;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_es7210_dev), TAG, "es7210 add failed");

    return ESP_OK;
}

static esp_err_t audio_hal_i2s_init(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(MIMI_AUDIO_I2S_NUM, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 256;

    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &s_i2s_tx, &s_i2s_rx), TAG, "i2s channel alloc failed");

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MIMI_AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = MIMI_I2S_MCLK,
            .bclk = MIMI_I2S_BCLK,
            .ws = MIMI_I2S_WS,
            .dout = MIMI_I2S_DOUT,
            .din = MIMI_I2S_DIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;

    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_i2s_tx, &std_cfg), TAG, "i2s tx init failed");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_i2s_rx, &std_cfg), TAG, "i2s rx init failed");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_i2s_tx), TAG, "i2s tx enable failed");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_i2s_rx), TAG, "i2s rx enable failed");
    return ESP_OK;
}

esp_err_t audio_hal_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(audio_hal_i2c_init(), TAG, "audio i2c init failed");
    ESP_RETURN_ON_ERROR(pca9557_init(), TAG, "pca9557 init failed");
    ESP_RETURN_ON_ERROR(audio_hal_i2s_init(), TAG, "audio i2s init failed");

    if (es8311_minimal_init() != ESP_OK) {
        ESP_LOGW(TAG, "ES8311 minimal init failed; continuing");
    }
    if (es7210_minimal_init() != ESP_OK) {
        ESP_LOGW(TAG, "ES7210 minimal init failed; continuing");
    }

    ESP_ERROR_CHECK_WITHOUT_ABORT(audio_hal_set_volume(70));
    ESP_ERROR_CHECK_WITHOUT_ABORT(audio_hal_enable_speaker(false));

    s_inited = true;
    ESP_LOGI(TAG, "Audio HAL initialized");
    return ESP_OK;
}

esp_err_t audio_hal_deinit(void)
{
    if (!s_inited) {
        return ESP_OK;
    }

    audio_hal_enable_speaker(false);

    if (s_i2s_tx) {
        i2s_channel_disable(s_i2s_tx);
    }
    if (s_i2s_rx) {
        i2s_channel_disable(s_i2s_rx);
    }
    if (s_i2s_tx) {
        i2s_del_channel(s_i2s_tx);
    }
    if (s_i2s_rx) {
        i2s_del_channel(s_i2s_rx);
    }
    s_i2s_tx = NULL;
    s_i2s_rx = NULL;

    if (s_pca9557_dev) {
        i2c_master_bus_rm_device(s_pca9557_dev);
        s_pca9557_dev = NULL;
    }
    if (s_es8311_dev) {
        i2c_master_bus_rm_device(s_es8311_dev);
        s_es8311_dev = NULL;
    }
    if (s_es7210_dev) {
        i2c_master_bus_rm_device(s_es7210_dev);
        s_es7210_dev = NULL;
    }
    if (s_i2c_bus) {
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
    }

    s_inited = false;
    ESP_LOGI(TAG, "Audio HAL deinitialized");
    return ESP_OK;
}

esp_err_t audio_hal_read_mic(void *buf, size_t len, size_t *bytes_read)
{
    if (!s_inited || !s_i2s_rx || !buf) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2s_channel_read(s_i2s_rx, buf, len, bytes_read, pdMS_TO_TICKS(100));
}

esp_err_t audio_hal_write_speaker(const void *buf, size_t len, size_t *bytes_written)
{
    if (!s_inited || !s_i2s_tx || !buf) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2s_channel_write(s_i2s_tx, buf, len, bytes_written, pdMS_TO_TICKS(200));
}

esp_err_t audio_hal_set_volume(uint8_t vol_percent)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }

    if (vol_percent > 100) {
        vol_percent = 100;
    }

    uint8_t reg = (uint8_t)((vol_percent * 0xff) / 100);
    esp_err_t err = i2c_write_reg(s_es8311_dev, 0x32, reg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "set volume failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t audio_hal_enable_speaker(bool enable)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    /* PCA9557 bit 1 controls PA. */
    return pca9557_set_bit(1, enable);
}
