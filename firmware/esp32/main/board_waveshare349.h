#pragma once
#include <stdbool.h>
#include "driver/i2c_master.h"
i2c_master_bus_handle_t board_waveshare349_bus(void);
bool board_waveshare349_amplifier(bool on);
bool board_waveshare349_touch(int *x, int *y);
