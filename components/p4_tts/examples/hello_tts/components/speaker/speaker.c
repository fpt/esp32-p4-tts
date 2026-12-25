#include "speaker.h"

#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"

/* Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3. Pins and codec setup after board_waveshare_p4_lcd43.c of
 * github.com/facebookincubator/muse-gadget-sdk, Copyright (c) Meta Platforms, Inc. and affiliates, Apache-2.0. */
#define I2C_SDA GPIO_NUM_7
#define I2C_SCL GPIO_NUM_8
#define I2S_MCLK GPIO_NUM_13
#define I2S_BCLK GPIO_NUM_12
#define I2S_WS GPIO_NUM_10
#define I2S_DOUT GPIO_NUM_9
#define PA_EN GPIO_NUM_53

static const char *TAG = "speaker";
static esp_codec_dev_handle_t s_dev;

esp_err_t speaker_init(int volume)
{
    i2c_master_bus_handle_t i2c;
    const i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_cfg, &i2c), TAG, "i2c");

    i2s_chan_handle_t tx;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;     /* silence, not the last samples, when nothing is written */
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, NULL), TAG, "i2s channel");
    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SPEAKER_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = I2S_MCLK, .bclk = I2S_BCLK, .ws = I2S_WS, .dout = I2S_DOUT, .din = I2S_GPIO_UNUSED },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std_cfg), TAG, "i2s mode");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "i2s on");

    audio_codec_i2s_cfg_t data_cfg = { .port = I2S_NUM_0, .tx_handle = tx };
    audio_codec_i2c_cfg_t ctrl_cfg = { .port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = i2c };
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&data_cfg);
    es8311_codec_cfg_t dac_cfg = {
        .ctrl_if = audio_codec_new_i2c_ctrl(&ctrl_cfg),
        .gpio_if = audio_codec_new_gpio(),
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = PA_EN,
        .use_mclk = true,
        .hw_gain = { .pa_voltage = 5.0, .codec_dac_voltage = 3.3 },
    };
    const audio_codec_if_t *dac = es8311_codec_new(&dac_cfg);
    ESP_RETURN_ON_FALSE(data && dac, ESP_FAIL, TAG, "ES8311 not responding");
    esp_codec_dev_cfg_t dev_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = dac, .data_if = data };
    s_dev = esp_codec_dev_new(&dev_cfg);
    ESP_RETURN_ON_FALSE(s_dev, ESP_FAIL, TAG, "codec device");
    esp_codec_dev_sample_info_t format = { .bits_per_sample = 16, .channel = 2, .sample_rate = SPEAKER_RATE };
    ESP_RETURN_ON_FALSE(esp_codec_dev_open(s_dev, &format) == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "codec open");
    speaker_volume(volume);
    return ESP_OK;
}

void speaker_volume(int percent)
{
    esp_codec_dev_set_out_vol(s_dev, percent);
}

void speaker_write(const int16_t *pcm, size_t n)
{
    static int16_t stereo[2 * 240];
    while (n) {
        size_t k = n < 240 ? n : 240;
        for (size_t i = 0; i < k; i++) {
            stereo[2 * i] = stereo[2 * i + 1] = pcm[i];
        }
        esp_codec_dev_write(s_dev, stereo, k * 4);
        pcm += k;
        n -= k;
    }
}
