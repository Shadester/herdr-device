// Speaker chime through the ES8311 codec (amp enable is expander pin 7, set in board_init).
#pragma once
#include <stdbool.h>

#include "driver/i2c_master.h"

void audio_init(i2c_master_bus_handle_t bus);  // after board_init
void audio_chime(void);                        // short chime, any task, does not block
void audio_alert(void);                        // "waiting for you": falling pair of notes, twice
void audio_set_volume(int vol, bool mute, bool save);  // 0..100; save = keep it across reboots (NVS)
void audio_get_volume(int *vol, bool *mute);
const char *audio_status(void);                // result of the last chime, for the /beep endpoint
