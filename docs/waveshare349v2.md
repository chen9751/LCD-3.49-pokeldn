# Waveshare 3.49 V2 port — initial bring-up
Target: ESP32-S3-Touch-LCD-3.49 V2 A, 16MB flash, 8MB octal PSRAM.
The upstream 128x64 scene is centered at 2x in a 640x172 landscape canvas; no LVGL.
Native LCD is 172x640, QSPI SPI3 CS9 CLK10 D0..3 GPIO11..14.
TE GPIO21 is not a status LED. BOOT GPIO0 remains an upstream button.
I2C0 SDA47 SCL48, TCA9554 BL bit1, reset bit5, SYS_EN bit6, NS_MODE bit7.
Active-low backlight GPIO42, 50 kHz. Do not call disp_on_off(true) with AXS15231B 2.1.1: init already sends 0x29.
Touch I2C1 SDA17 SCL18; native coordinates rotate to logical x=639-y, y=x. Touch API is present but not wired to commands.
ES8311 uses MCLK7 BCLK15 WS46 DOUT45. Dedicated V2 speaker now uses esp_codec_dev and 24 kHz TDM based on the AI robot board driver; physical validation required. ES7210 DIN6 is not yet initialized; microphone, TF, ADC and power-off UI remain pending.
USB binary transport: do not enable console/log output. BLE not enabled for initial build.
Build via Waveshare 3.49 V2 firmware Actions. This port is untested until CI and physical validation pass. Do not flash merged image over existing firmware without backing up settings and partition table.

Defaults: brightness 20%, dim 5%, speaker volume 60% (codec volume API). Centralized in board_waveshare349_config.h. These are boot defaults, not persisted user preferences. Microphone stays unallocated by default. Shared TCA9554 updates are serialized between display and speaker tasks.
