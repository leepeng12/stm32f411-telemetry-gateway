#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stdint.h>

void board_init(void);
void board_led_set(bool on);
void board_led_toggle(void);
uint32_t board_button_count(void);
float board_temperature_c(void);
uint32_t board_reset_flags(void);
void board_watchdog_start(void);
void board_watchdog_feed(void);

#endif
