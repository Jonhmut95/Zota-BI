#ifndef DISPLAY_H
#define DISPLAY_H

#include "uart_protocol.h"

#include <stdint.h>

void display_update(const BiTelemetry *telemetry, uint32_t now_ms,
                    uint8_t page);
void display_set_clock(uint32_t frequency_hz);
void display_show_settings(uint8_t contrast_percent, uint32_t clock_hz);
void display_show_contrast(uint8_t contrast_percent);
void display_show_button_error(void);

#endif
