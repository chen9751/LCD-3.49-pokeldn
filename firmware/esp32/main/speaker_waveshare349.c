/* Dedicated V2 playback; follows the tested esp32-ai-robot codec/TDM setup.
 * No microphone channel or capture task is allocated in the default firmware. */
#include "driver/i2s_tdm.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "board_waveshare349.h"
#include "board_waveshare349_config.h"
#include "scene.h"
#include "sfx.h"
#include "speaker.h"

#define CHUNK (SFX_RATE / 100)
static QueueHandle_t cues;
static i2s_chan_handle_t tx;
static esp_codec_dev_handle_t playback;
static const audio_codec_gpio_if_t *gpio_if;
static const audio_codec_ctrl_if_t *ctrl_if;
static const audio_codec_data_if_t *data_if;
static const audio_codec_if_t *codec_if;

static bool audio_start(void)
{
    i2c_master_bus_handle_t bus = board_waveshare349_bus();
    if (!bus) return false;
    i2s_chan_config_t ch = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    ch.auto_clear = true;
    ch.dma_desc_num = 3;
    ch.dma_frame_num = 128;
    if (i2s_new_channel(&ch, &tx, NULL) != ESP_OK) return false;
    i2s_tdm_config_t cfg = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(SFX_RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(32, I2S_SLOT_MODE_STEREO,
            I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
        .gpio_cfg = {.mclk = WAVESHARE349_AUDIO_MCLK, .bclk = WAVESHARE349_AUDIO_BCLK,
            .ws = WAVESHARE349_AUDIO_WS, .dout = WAVESHARE349_AUDIO_DOUT, .din = I2S_GPIO_UNUSED},
    };
    cfg.slot_cfg.total_slot = 4;
    if (i2s_channel_init_tdm_mode(tx, &cfg) != ESP_OK || i2s_channel_enable(tx) != ESP_OK) return false;
    gpio_if = audio_codec_new_gpio();
    audio_codec_i2s_cfg_t data = {.port = I2S_NUM_0, .tx_handle = tx};
    data_if = audio_codec_new_i2s_data(&data);
    audio_codec_i2c_cfg_t ctrl = {.port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    ctrl_if = audio_codec_new_i2c_ctrl(&ctrl);
    if (!gpio_if || !data_if || !ctrl_if) return false;
    es8311_codec_cfg_t codec = {.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .ctrl_if = ctrl_if, .gpio_if = gpio_if, .pa_pin = -1, .use_mclk = true, .hw_gain.pa_gain = 6};
    codec_if = es8311_codec_new(&codec);
    if (!codec_if) return false;
    esp_codec_dev_cfg_t dev = {.codec_if = codec_if, .data_if = data_if, .dev_type = ESP_CODEC_DEV_TYPE_OUT};
    playback = esp_codec_dev_new(&dev);
    if (!playback) return false;
    esp_codec_dev_sample_info_t fs = {.sample_rate = SFX_RATE, .channel = 2, .bits_per_sample = 16};
    if (esp_codec_dev_open(playback, &fs) != ESP_CODEC_DEV_OK) return false;
    return esp_codec_dev_set_out_vol(playback, WAVESHARE349_DEFAULT_VOLUME) == ESP_CODEC_DEV_OK;
}
static void write_chunk(const int16_t *mono, size_t n)
{
    int16_t stereo[CHUNK * 2];
    for (size_t i = 0; i < n; ++i) stereo[2*i] = stereo[2*i+1] = mono[i];
    esp_codec_dev_write(playback, stereo, n * 2 * sizeof(int16_t));
}
static void worker(void *arg)
{
    (void)arg;
    int16_t mono[CHUNK];
    uint8_t cue = SOUND_NONE;
    for (;;) {
        if (cue == SOUND_NONE) {
            if (xQueueReceive(cues, &cue, pdMS_TO_TICKS(600)) != pdTRUE) {
                board_waveshare349_amplifier(false);
                xQueueReceive(cues, &cue, portMAX_DELAY);
            }
            if (!board_waveshare349_amplifier(true)) { cue = SOUND_NONE; continue; }
        }
        uint8_t playing = cue;
        cue = SOUND_NONE;
        for (size_t at = 0, n; (n = sfx_render(playing, at, mono, CHUNK)); at += n) {
            write_chunk(mono, n);
            if (xQueueReceive(cues, &cue, 0) == pdTRUE) break;
        }
        for (size_t i = 0; i < CHUNK; ++i) mono[i] = 0;
        write_chunk(mono, CHUNK);
    }
}
bool speaker_start(void)
{
    if (!audio_start()) return false;
    cues = xQueueCreate(4, sizeof(uint8_t));
    if (!cues) return false;
    if (xTaskCreatePinnedToCore(worker, "speaker", 4096, NULL, 1, NULL, configNUMBER_OF_CORES - 1) != pdPASS) {
        vQueueDelete(cues); cues = NULL; return false;
    }
    return true;
}
void speaker_play(uint8_t cue)
{
    if (cues && cue != SOUND_NONE && cue < SOUNDS) xQueueSend(cues, &cue, 0);
}
