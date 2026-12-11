/* Waveshare ESP32-S3-Touch-LCD-3.49 V2 only.
 * Hardware mapping and panel init derived from chen9751/esp32-ai-robot.
 * Keep native 172x640 transfers; logical landscape is 640x172. */
#include <string.h>
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "esp_heap_caps.h"
#include "esp_lcd_axs15231b.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "esp_io_expander.h"
#include "esp_io_expander_tca9554.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "board_waveshare349.h"
#include "board_waveshare349_config.h"
#include "panel.h"
#include "screen.h"
#include "scene.h"

#define W 172
#define H 640
#define ROWS 16
#define BL (1ULL << 1)
#define RST (1ULL << 5)
#define SYS (1ULL << 6)
#define NS (1ULL << 7)
static i2c_master_bus_handle_t sys_bus, touch_bus;
static esp_io_expander_handle_t exio;
static esp_lcd_panel_io_handle_t io, touch_io;
static esp_lcd_panel_handle_t lcd;
static esp_lcd_touch_handle_t touch;
static SemaphoreHandle_t done, exio_lock;
static uint16_t *pixels;
static bool pending, shown;
static uint8_t previous[SCREEN_BYTES];
static const axs15231b_lcd_init_cmd_t init_cmds[] = {
    {0x11, NULL, 0, 100}, {0x29, NULL, 0, 100},
};
#define OK(expr) do { if ((expr) != ESP_OK) return false; } while (0)

i2c_master_bus_handle_t board_waveshare349_bus(void) { return sys_bus; }
bool board_waveshare349_amplifier(bool on)
{
    if (!exio || !exio_lock || xSemaphoreTake(exio_lock, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    bool ok = esp_io_expander_set_level(exio, NS, on ? 1 : 0) == ESP_OK;
    xSemaphoreGive(exio_lock);
    return ok;
}
static bool bus_init(int port, int sda, int scl, i2c_master_bus_handle_t *out)
{
    const i2c_master_bus_config_t cfg = {
        .i2c_port = port, .sda_io_num = sda, .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus(&cfg, out) == ESP_OK;
}
static bool transfer_done(esp_lcd_panel_io_handle_t p, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    (void)p; (void)e; (void)ctx;
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(done, &wake);
    return wake == pdTRUE;
}
static bool wait_dma(void)
{
    if (!pending) return true;
    if (xSemaphoreTake(done, pdMS_TO_TICKS(200)) != pdTRUE) return false;
    pending = false;
    return true;
}
static uint16_t wire_color(uint32_t c)
{
    uint16_t v = ((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 31);
    return (uint16_t)((v << 8) | (v >> 8));
}
static bool draw(const uint8_t *frame)
{
    const uint16_t lit = wire_color(SCREEN_LIT_RGB), dark = wire_color(SCREEN_DARK_RGB);
    for (int ny = 0; ny < H; ny += ROWS) {
        if (!wait_dma()) return false;
        for (int r = 0; r < ROWS; ++r) {
            int lx = H - 1 - (ny + r);
            for (int nx = 0; nx < W; ++nx) {
                int x = lx - (640 - SCREEN_W * 2) / 2;
                int y = nx - (172 - SCREEN_H * 2) / 2;
                pixels[r * W + nx] = frame && x >= 0 && x < SCREEN_W * 2 &&
                    y >= 0 && y < SCREEN_H * 2 && fb_get(frame, x / 2, y / 2) ? lit : dark;
            }
        }
        if (esp_lcd_panel_draw_bitmap(lcd, 0, ny, W, ny + ROWS, pixels) != ESP_OK) return false;
        pending = true;
    }
    return wait_dma();
}
bool panel_power(uint8_t power)
{
    if (!exio || power > SCENE_OFF) return false;
    unsigned percent = power == SCENE_OFF ? 0 :
        power == SCENE_ON ? WAVESHARE349_DEFAULT_BRIGHTNESS : WAVESHARE349_DIM_BRIGHTNESS;
    unsigned brightness = percent ? 90 + ((percent - 1) * 165 + 49) / 99 : 0;
    unsigned duty = 255 - brightness;
    OK(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, duty));
    OK(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1));
    if (!exio_lock || xSemaphoreTake(exio_lock, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    bool ok = esp_io_expander_set_level(exio, BL, percent != 0) == ESP_OK;
    xSemaphoreGive(exio_lock);
    return ok;
}
static void touch_init(void)
{
    if (!bus_init(1, 17, 18, &touch_bus)) return;
    esp_lcd_panel_io_i2c_config_t cfg = ESP_LCD_TOUCH_IO_I2C_AXS15231B_CONFIG_EX(300000);
    if (esp_lcd_new_panel_io_i2c(touch_bus, &cfg, &touch_io) != ESP_OK) return;
    const esp_lcd_touch_config_t tc = {
        .x_max = 640, .y_max = 172, .rst_gpio_num = -1, .int_gpio_num = -1,
        .flags = {.swap_xy = 1, .mirror_x = 1},
    };
    if (esp_lcd_touch_new_i2c_axs15231b(touch_io, &tc, &touch) != ESP_OK) touch = NULL;
}
bool board_waveshare349_touch(int *x, int *y)
{
    uint16_t nx, ny; uint8_t count = 0;
    if (!touch || !x || !y || esp_lcd_touch_read_data(touch) != ESP_OK ||
        !esp_lcd_touch_get_coordinates(touch, &nx, &ny, NULL, &count, 1) || !count) return false;
    if (nx >= W || ny >= H) return false;
    *x = H - 1 - ny; *y = nx;
    return true;
}
bool panel_init(void)
{
    const ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT, .timer_num = LEDC_TIMER_3,
        .freq_hz = 50000, .clk_cfg = LEDC_AUTO_CLK};
    const ledc_channel_config_t channel = {.gpio_num = 42, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_1, .timer_sel = LEDC_TIMER_3, .duty = 255};
    OK(ledc_timer_config(&timer)); OK(ledc_channel_config(&channel));
    if (!bus_init(0, 47, 48, &sys_bus)) return false;
    OK(esp_io_expander_new_i2c_tca9554(sys_bus, ESP_IO_EXPANDER_I2C_TCA9554_ADDRESS_000, &exio));
    OK(esp_io_expander_set_dir(exio, BL | RST | SYS | NS, IO_EXPANDER_OUTPUT));
    OK(esp_io_expander_set_level(exio, SYS | RST, 1));
    OK(esp_io_expander_set_level(exio, BL | NS, 0));
    exio_lock = xSemaphoreCreateMutex();
    done = xSemaphoreCreateBinary();
    pixels = heap_caps_malloc(W * ROWS * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!exio_lock || !done || !pixels) return false;
    const spi_bus_config_t bus = AXS15231B_PANEL_BUS_QSPI_CONFIG(10, 11, 12, 13, 14, W * ROWS * 2);
    OK(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO));
    const esp_lcd_panel_io_spi_config_t cfg = AXS15231B_PANEL_IO_QSPI_CONFIG(9, transfer_done, NULL);
    OK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI3_HOST, &cfg, &io));
    axs15231b_vendor_config_t vendor = {.init_cmds = init_cmds,
        .init_cmds_size = sizeof(init_cmds) / sizeof(init_cmds[0]), .flags.use_qspi_interface = 1};
    const esp_lcd_panel_dev_config_t pc = {.reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel = 16, .vendor_config = &vendor};
    OK(esp_lcd_new_panel_axs15231b(io, &pc, &lcd));
    vTaskDelay(pdMS_TO_TICKS(30));
    OK(esp_io_expander_set_level(exio, RST, 0));
    vTaskDelay(pdMS_TO_TICKS(250));
    OK(esp_io_expander_set_level(exio, RST, 1));
    vTaskDelay(pdMS_TO_TICKS(30));
    OK(esp_lcd_panel_init(lcd));
    /* Driver 2.1.1 reverses disp_on_off semantics: init already sends 0x29. */
    touch_init();
    return draw(NULL) && panel_power(SCENE_ON);
}
void panel_present(const uint8_t *frame)
{
    if (shown && !memcmp(previous, frame, SCREEN_BYTES)) return;
    shown = draw(frame);
    if (shown) memcpy(previous, frame, SCREEN_BYTES);
}
