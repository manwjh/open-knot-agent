#pragma once
#include <stdint.h>
#include "driver/i2s_std.h"
int knot_audio_open(uint32_t rate);
int knot_audio_mic_on(void);
void knot_audio_mic_off(void);
i2s_chan_handle_t knot_audio_tx(void);
i2s_chan_handle_t knot_audio_rx(void);
