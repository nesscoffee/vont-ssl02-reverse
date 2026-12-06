#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_err.h"

typedef struct {
    gpio_num_t gpio;
    gpio_num_t input_gpio;
    uint32_t bit0_low_us;
    uint32_t bit0_high_us;
    uint32_t bit1_low_us;
    uint32_t bit1_high_us;
    uint32_t sample_delay_us;
    bool msb_first;
    bool edge_sync_read;
} swire_rmt_config_t;

esp_err_t swire_rmt_init(const swire_rmt_config_t *config);
esp_err_t swire_rmt_configure_gpio(gpio_num_t gpio);
esp_err_t swire_rmt_configure_input_gpio(gpio_num_t gpio);
void swire_rmt_set_config(const swire_rmt_config_t *config);

void swire_rmt_release(void);
void swire_rmt_drive_low(void);
int swire_rmt_read_level(void);

uint32_t swire_rmt_bit_time_us(void);

esp_err_t swire_rmt_write_master_byte(uint8_t value, bool command_bit);
esp_err_t swire_rmt_read_slave_byte(uint8_t *value);
esp_err_t swire_rmt_debug_read_slot(uint32_t *low_pulses, size_t max_pulses, size_t *pulse_count);
esp_err_t swire_rmt_debug_read_frame(uint32_t addr, uint8_t address_len, uint32_t *low_pulses, size_t max_pulses, size_t *pulse_count);
esp_err_t swire_rmt_write_frame(uint32_t addr, uint8_t address_len, const uint8_t *bytes, size_t count);
esp_err_t swire_rmt_read_frame(uint32_t addr, uint8_t address_len, uint8_t *bytes, size_t count);
