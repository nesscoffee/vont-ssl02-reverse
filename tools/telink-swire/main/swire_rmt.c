#include "swire_rmt.h"

#include <stdlib.h>
#include <string.h>

#include "driver/rmt_encoder.h"
#include "driver/rmt_rx.h"
#include "driver/rmt_tx.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#define SWIRE_RMT_TAG "swire-rmt"
#define SWIRE_RMT_RESOLUTION_HZ 10000000
#define SWIRE_RMT_TICKS_PER_US (SWIRE_RMT_RESOLUTION_HZ / 1000000U)
#define SWIRE_BITS_PER_MASTER_BYTE 10
#define SWIRE_READ_SLOT_BITS 10
#define SWIRE_RX_TIMEOUT_MS 20
#define SWIRE_RX_SYMBOLS 64
// GPIO TX is kept because it reliably seizes/stops the target. RMT RX runs at
// 10 MHz so it can distinguish the target's sub-microsecond read pulses.
#define SWIRE_FORCE_GPIO_TX 1
#define SWIRE_FORCE_GPIO_RX 0

static swire_rmt_config_t g_cfg = {
    .gpio = GPIO_NUM_4,
    .input_gpio = GPIO_NUM_4,
    .bit0_low_us = 1,
    .bit0_high_us = 4,
    .bit1_low_us = 4,
    .bit1_high_us = 1,
    .sample_delay_us = 2,
    .msb_first = true,
    .edge_sync_read = false,
};

static bool g_rmt_installed;
static bool g_rx_available;
static gpio_num_t g_installed_gpio = GPIO_NUM_NC;
static gpio_num_t g_installed_input_gpio = GPIO_NUM_NC;
static rmt_channel_handle_t g_tx_channel;
static rmt_channel_handle_t g_rx_channel;
static rmt_encoder_handle_t g_copy_encoder;
static QueueHandle_t g_rx_queue;
static rmt_symbol_word_t g_rx_symbols[SWIRE_RX_SYMBOLS];

static void delay_us(uint32_t us);
static void gpio_read_trigger(void);
static void gpio_manual_begin(void);
static void gpio_manual_end(void);

static uint16_t duration_ticks(uint32_t us)
{
    if (us == 0) {
        return 1;
    }
    uint32_t ticks = us * SWIRE_RMT_TICKS_PER_US;
    if (ticks > 0x7fff) {
        return 0x7fff;
    }
    return (uint16_t)ticks;
}

static rmt_symbol_word_t bit_symbol(bool bit)
{
    rmt_symbol_word_t symbol = {
        .duration0 = duration_ticks(bit ? g_cfg.bit1_low_us : g_cfg.bit0_low_us),
        .level0 = 0,
        .duration1 = duration_ticks(bit ? g_cfg.bit1_high_us : g_cfg.bit0_high_us),
        .level1 = 1,
    };
    return symbol;
}

uint32_t swire_rmt_bit_time_us(void)
{
    uint32_t zero_time = g_cfg.bit0_low_us + g_cfg.bit0_high_us;
    uint32_t one_time = g_cfg.bit1_low_us + g_cfg.bit1_high_us;
    return zero_time > one_time ? zero_time : one_time;
}

void swire_rmt_release(void)
{
    gpio_set_level(g_cfg.gpio, 1);
}

void swire_rmt_drive_low(void)
{
    gpio_set_level(g_cfg.gpio, 0);
}

int swire_rmt_read_level(void)
{
    return gpio_get_level(g_cfg.input_gpio);
}

esp_err_t swire_rmt_configure_gpio(gpio_num_t gpio)
{
    g_cfg.gpio = gpio;

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ESP_RETURN_ON_ERROR(gpio_config(&io), SWIRE_RMT_TAG, "configure GPIO failed");
    swire_rmt_release();
    return ESP_OK;
}

esp_err_t swire_rmt_configure_input_gpio(gpio_num_t gpio)
{
    g_cfg.input_gpio = gpio;

    if (gpio == g_cfg.gpio) {
        return ESP_OK;
    }

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    return gpio_config(&io);
}

void swire_rmt_set_config(const swire_rmt_config_t *config)
{
    if (config == NULL) {
        return;
    }

    g_cfg = *config;
}

static bool rx_done_callback(rmt_channel_handle_t channel,
                             const rmt_rx_done_event_data_t *edata,
                             void *user_ctx)
{
    (void)channel;

    BaseType_t high_task_wakeup = pdFALSE;
    xQueueSendFromISR((QueueHandle_t)user_ctx, edata, &high_task_wakeup);
    return high_task_wakeup == pdTRUE;
}

static void uninstall_rmt(void)
{
    if (!g_rmt_installed) {
        return;
    }

    if (g_tx_channel != NULL) {
        rmt_disable(g_tx_channel);
        rmt_del_channel(g_tx_channel);
        g_tx_channel = NULL;
    }
    if (g_rx_channel != NULL) {
        rmt_disable(g_rx_channel);
        rmt_del_channel(g_rx_channel);
        g_rx_channel = NULL;
    }
    if (g_copy_encoder != NULL) {
        rmt_del_encoder(g_copy_encoder);
        g_copy_encoder = NULL;
    }
    if (g_rx_queue != NULL) {
        vQueueDelete(g_rx_queue);
        g_rx_queue = NULL;
    }

    g_rmt_installed = false;
    g_rx_available = false;
    g_installed_gpio = GPIO_NUM_NC;
    g_installed_input_gpio = GPIO_NUM_NC;
}

static esp_err_t install_rmt(void)
{
    if (g_rmt_installed && g_installed_gpio == g_cfg.gpio && g_installed_input_gpio == g_cfg.input_gpio) {
        return ESP_OK;
    }

    if (g_rmt_installed) {
        uninstall_rmt();
    }

    rmt_tx_channel_config_t tx_config = {
        .gpio_num = g_cfg.gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = SWIRE_RMT_RESOLUTION_HZ,
        .mem_block_symbols = 48,
        .trans_queue_depth = 4,
        .flags.invert_out = false,
        .flags.with_dma = false,
        .flags.init_level = 1,
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&tx_config, &g_tx_channel), SWIRE_RMT_TAG, "new TX channel failed");

    rmt_rx_channel_config_t rx_config = {
        .gpio_num = g_cfg.input_gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = SWIRE_RMT_RESOLUTION_HZ,
        .mem_block_symbols = 48,
        .flags.invert_in = false,
        .flags.with_dma = false,
    };
    esp_err_t rx_err = rmt_new_rx_channel(&rx_config, &g_rx_channel);
    if (rx_err == ESP_OK) {
        g_rx_queue = xQueueCreate(1, sizeof(rmt_rx_done_event_data_t));
        if (g_rx_queue == NULL) {
            uninstall_rmt();
            return ESP_ERR_NO_MEM;
        }

        rmt_rx_event_callbacks_t rx_callbacks = {
            .on_recv_done = rx_done_callback,
        };
        ESP_RETURN_ON_ERROR(rmt_rx_register_event_callbacks(g_rx_channel, &rx_callbacks, g_rx_queue),
                            SWIRE_RMT_TAG,
                            "RX callback register failed");
        ESP_RETURN_ON_ERROR(rmt_enable(g_rx_channel), SWIRE_RMT_TAG, "RX enable failed");
        g_rx_available = true;
    } else {
        ESP_LOGW(SWIRE_RMT_TAG, "RMT RX unavailable, using GPIO receive fallback: 0x%x", rx_err);
        g_rx_channel = NULL;
        g_rx_available = false;
    }

    rmt_copy_encoder_config_t copy_config = {};
    ESP_RETURN_ON_ERROR(rmt_new_copy_encoder(&copy_config, &g_copy_encoder), SWIRE_RMT_TAG, "new copy encoder failed");

    ESP_RETURN_ON_ERROR(rmt_enable(g_tx_channel), SWIRE_RMT_TAG, "TX enable failed");

    // Keep the pad open-drain after RMT attaches to the GPIO matrix: high means release.
    ESP_RETURN_ON_ERROR(gpio_set_direction(g_cfg.gpio, GPIO_MODE_INPUT_OUTPUT_OD), SWIRE_RMT_TAG, "GPIO open-drain failed");
    ESP_RETURN_ON_ERROR(gpio_set_pull_mode(g_cfg.gpio, GPIO_PULLUP_ONLY), SWIRE_RMT_TAG, "GPIO pull-up failed");
    swire_rmt_release();

    g_rmt_installed = true;
    g_installed_gpio = g_cfg.gpio;
    g_installed_input_gpio = g_cfg.input_gpio;
    return ESP_OK;
}

esp_err_t swire_rmt_init(const swire_rmt_config_t *config)
{
    swire_rmt_set_config(config);
    ESP_RETURN_ON_ERROR(swire_rmt_configure_gpio(g_cfg.gpio), SWIRE_RMT_TAG, "GPIO init failed");
    ESP_RETURN_ON_ERROR(swire_rmt_configure_input_gpio(g_cfg.input_gpio), SWIRE_RMT_TAG, "input GPIO init failed");
    return install_rmt();
}

static void append_swire_bit(rmt_symbol_word_t *symbols, size_t *symbol_count, bool bit)
{
    symbols[(*symbol_count)++] = bit_symbol(bit);
}

static void append_master_byte(rmt_symbol_word_t *symbols, size_t *symbol_count, uint8_t value, bool command_bit)
{
    append_swire_bit(symbols, symbol_count, command_bit);

    for (int bit = 0; bit < 8; bit++) {
        int shift = g_cfg.msb_first ? (7 - bit) : bit;
        append_swire_bit(symbols, symbol_count, ((value >> shift) & 1U) != 0);
    }

    append_swire_bit(symbols, symbol_count, false);
}

static esp_err_t tx_symbols(const rmt_symbol_word_t *symbols, size_t symbol_count)
{
    if (symbols == NULL || symbol_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (SWIRE_FORCE_GPIO_TX) {
        gpio_manual_begin();
        for (size_t i = 0; i < symbol_count; i++) {
            if (symbols[i].level0 == 0) {
                swire_rmt_drive_low();
            } else {
                swire_rmt_release();
            }
            delay_us(symbols[i].duration0);

            if (symbols[i].level1 == 0) {
                swire_rmt_drive_low();
            } else {
                swire_rmt_release();
            }
            delay_us(symbols[i].duration1);
        }
        gpio_manual_end();
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(install_rmt(), SWIRE_RMT_TAG, "RMT not installed");

    rmt_transmit_config_t tx_config = {
        .loop_count = 0,
    };
    ESP_RETURN_ON_ERROR(rmt_transmit(g_tx_channel,
                                     g_copy_encoder,
                                     symbols,
                                     symbol_count * sizeof(rmt_symbol_word_t),
                                     &tx_config),
                        SWIRE_RMT_TAG,
                        "RMT transmit failed");
    ESP_RETURN_ON_ERROR(rmt_tx_wait_all_done(g_tx_channel, pdMS_TO_TICKS(1000)),
                        SWIRE_RMT_TAG,
                        "RMT TX timeout");
    swire_rmt_release();
    return ESP_OK;
}

esp_err_t swire_rmt_write_master_byte(uint8_t value, bool command_bit)
{
    rmt_symbol_word_t symbols[SWIRE_BITS_PER_MASTER_BYTE] = {0};
    size_t symbol_count = 0;
    append_master_byte(symbols, &symbol_count, value, command_bit);
    return tx_symbols(symbols, symbol_count);
}

static esp_err_t tx_frame_prefix(uint32_t addr, uint8_t address_len, bool read)
{
    size_t max_symbols = (1U + address_len + 1U) * SWIRE_BITS_PER_MASTER_BYTE;
    rmt_symbol_word_t *symbols = calloc(max_symbols, sizeof(*symbols));
    if (symbols == NULL) {
        return ESP_ERR_NO_MEM;
    }

    size_t symbol_count = 0;
    append_master_byte(symbols, &symbol_count, 0x5a, true);
    if (address_len == 3) {
        append_master_byte(symbols, &symbol_count, (uint8_t)(addr >> 16), false);
    }
    append_master_byte(symbols, &symbol_count, (uint8_t)(addr >> 8), false);
    append_master_byte(symbols, &symbol_count, (uint8_t)addr, false);
    append_master_byte(symbols, &symbol_count, read ? 0x80 : 0x00, false);

    esp_err_t err = tx_symbols(symbols, symbol_count);
    free(symbols);
    return err;
}

static esp_err_t tx_frame_end(void)
{
    return swire_rmt_write_master_byte(0xff, true);
}

esp_err_t swire_rmt_write_frame(uint32_t addr, uint8_t address_len, const uint8_t *bytes, size_t count)
{
    if (bytes == NULL || count == 0 || (address_len != 2 && address_len != 3)) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t max_symbols = (1U + address_len + 1U + count + 1U) * SWIRE_BITS_PER_MASTER_BYTE;
    rmt_symbol_word_t *symbols = calloc(max_symbols, sizeof(*symbols));
    if (symbols == NULL) {
        return ESP_ERR_NO_MEM;
    }

    size_t symbol_count = 0;
    append_master_byte(symbols, &symbol_count, 0x5a, true);
    if (address_len == 3) {
        append_master_byte(symbols, &symbol_count, (uint8_t)(addr >> 16), false);
    }
    append_master_byte(symbols, &symbol_count, (uint8_t)(addr >> 8), false);
    append_master_byte(symbols, &symbol_count, (uint8_t)addr, false);
    append_master_byte(symbols, &symbol_count, 0x00, false);

    for (size_t i = 0; i < count; i++) {
        append_master_byte(symbols, &symbol_count, bytes[i], false);
    }

    append_master_byte(symbols, &symbol_count, 0xff, true);
    esp_err_t err = tx_symbols(symbols, symbol_count);
    free(symbols);
    return err;
}

static void append_read_slot(rmt_symbol_word_t *symbols, size_t *symbol_count)
{
    append_swire_bit(symbols, symbol_count, false);

    uint32_t bit_time = swire_rmt_bit_time_us();
    rmt_symbol_word_t release = {
        .duration0 = duration_ticks(bit_time * (SWIRE_READ_SLOT_BITS - 1U)),
        .level0 = 1,
        .duration1 = 1,
        .level1 = 1,
    };
    symbols[(*symbol_count)++] = release;
}

static void collect_low_pulse(uint32_t duration, uint32_t *pulses, size_t *pulse_count, size_t max_pulses)
{
    if (duration == 0 || *pulse_count >= max_pulses) {
        return;
    }

    pulses[(*pulse_count)++] = duration;
}

static void drain_rx_queue(void);

static void reset_rx_channel(void)
{
    if (g_rx_channel == NULL) {
        return;
    }

    rmt_disable(g_rx_channel);
    rmt_enable(g_rx_channel);
    drain_rx_queue();
}

static esp_err_t decode_read_byte(const rmt_symbol_word_t *symbols, size_t symbol_count, uint8_t *value)
{
    uint32_t pulses[16] = {0};
    size_t pulse_count = 0;

    for (size_t i = 0; i < symbol_count; i++) {
        if (symbols[i].level0 == 0) {
            collect_low_pulse(symbols[i].duration0, pulses, &pulse_count, 16);
        }
        if (symbols[i].level1 == 0) {
            collect_low_pulse(symbols[i].duration1, pulses, &pulse_count, 16);
        }
    }

    if (pulse_count < 8) {
        return ESP_ERR_TIMEOUT;
    }

    uint32_t threshold = ((g_cfg.bit0_low_us + g_cfg.bit1_low_us) * SWIRE_RMT_TICKS_PER_US) / 2U;
    if (threshold == 0) {
        threshold = 1;
    }

    uint8_t out = 0;
    size_t first_data_pulse = pulse_count >= 9 ? 1 : 0;
    for (int bit = 0; bit < 8; bit++) {
        uint32_t low_width = pulses[first_data_pulse + bit];
        bool bit_value = low_width > threshold;
        int shift = g_cfg.msb_first ? (7 - bit) : bit;
        if (bit_value) {
            out |= (uint8_t)(1U << shift);
        }
    }

    *value = out;
    return ESP_OK;
}

esp_err_t swire_rmt_debug_read_slot(uint32_t *low_pulses, size_t max_pulses, size_t *pulse_count)
{
    if (low_pulses == NULL || pulse_count == NULL || max_pulses == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    *pulse_count = 0;
    ESP_RETURN_ON_ERROR(install_rmt(), SWIRE_RMT_TAG, "RMT not installed");

    if (SWIRE_FORCE_GPIO_RX || !g_rx_available) {
        gpio_manual_begin();
        gpio_read_trigger();

        uint32_t bit_time = swire_rmt_bit_time_us();
        bool in_low = false;
        uint32_t low_run_us = 0;
        for (uint32_t elapsed = 0; elapsed < (bit_time * SWIRE_READ_SLOT_BITS + 4U); elapsed++) {
            if (swire_rmt_read_level() == 0) {
                in_low = true;
                low_run_us++;
            } else if (in_low) {
                collect_low_pulse(low_run_us, low_pulses, pulse_count, max_pulses);
                in_low = false;
                low_run_us = 0;
            }
            delay_us(1);
        }
        if (in_low) {
            collect_low_pulse(low_run_us, low_pulses, pulse_count, max_pulses);
        }

        gpio_manual_end();
        return ESP_OK;
    }

    drain_rx_queue();

    uint32_t bit_time = swire_rmt_bit_time_us();
    rmt_receive_config_t rx_config = {
        .signal_range_min_ns = 0,
        .signal_range_max_ns = bit_time * 16U * 1000U,
    };
    ESP_RETURN_ON_ERROR(rmt_receive(g_rx_channel, g_rx_symbols, sizeof(g_rx_symbols), &rx_config),
                        SWIRE_RMT_TAG,
                        "RMT receive start failed");

    rmt_symbol_word_t slot[2] = {0};
    size_t slot_symbols = 0;
    append_read_slot(slot, &slot_symbols);
    ESP_RETURN_ON_ERROR(tx_symbols(slot, slot_symbols), SWIRE_RMT_TAG, "read slot TX failed");

    rmt_rx_done_event_data_t rx_data = {0};
    if (xQueueReceive(g_rx_queue, &rx_data, pdMS_TO_TICKS(SWIRE_RX_TIMEOUT_MS)) != pdTRUE) {
        reset_rx_channel();
        return ESP_ERR_TIMEOUT;
    }

    for (size_t i = 0; i < rx_data.num_symbols; i++) {
        if (rx_data.received_symbols[i].level0 == 0) {
            collect_low_pulse(rx_data.received_symbols[i].duration0, low_pulses, pulse_count, max_pulses);
        }
        if (rx_data.received_symbols[i].level1 == 0) {
            collect_low_pulse(rx_data.received_symbols[i].duration1, low_pulses, pulse_count, max_pulses);
        }
    }

    return ESP_OK;
}

esp_err_t swire_rmt_debug_read_frame(uint32_t addr,
                                     uint8_t address_len,
                                     uint32_t *low_pulses,
                                     size_t max_pulses,
                                     size_t *pulse_count)
{
    if (low_pulses == NULL || pulse_count == NULL || max_pulses == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(tx_frame_prefix(addr, address_len, true), SWIRE_RMT_TAG, "debug read prefix failed");
    esp_err_t read_err = swire_rmt_debug_read_slot(low_pulses, max_pulses, pulse_count);
    esp_err_t end_err = tx_frame_end();
    return read_err != ESP_OK ? read_err : end_err;
}

static void drain_rx_queue(void)
{
    if (g_rx_queue == NULL) {
        return;
    }

    rmt_rx_done_event_data_t rx_data = {0};
    while (xQueueReceive(g_rx_queue, &rx_data, 0) == pdTRUE) {
    }
}

static void delay_us(uint32_t us)
{
    if (us > 0) {
        esp_rom_delay_us(us);
    }
}

static void gpio_read_trigger(void)
{
    swire_rmt_drive_low();
    delay_us(g_cfg.bit0_low_us);
    swire_rmt_release();
}

static void gpio_manual_begin(void)
{
    if (g_tx_channel != NULL) {
        rmt_disable(g_tx_channel);
    }
    gpio_set_direction(g_cfg.gpio, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_pull_mode(g_cfg.gpio, GPIO_PULLUP_ONLY);
    swire_rmt_release();
}

static void gpio_manual_end(void)
{
    swire_rmt_release();
    if (g_tx_channel != NULL) {
        rmt_enable(g_tx_channel);
    }
}

static esp_err_t wait_for_level(int level, uint32_t timeout_us)
{
    int64_t deadline = esp_timer_get_time() + timeout_us;
    while (esp_timer_get_time() < deadline) {
        if (swire_rmt_read_level() == level) {
            return ESP_OK;
        }
    }
    return ESP_ERR_TIMEOUT;
}

static uint32_t measure_low_pulse_us(uint32_t max_us)
{
    int64_t start = esp_timer_get_time();
    int64_t deadline = start + max_us;
    while (esp_timer_get_time() < deadline) {
        if (swire_rmt_read_level() != 0) {
            int64_t duration = esp_timer_get_time() - start;
            return duration > 0 ? (uint32_t)duration : 1;
        }
    }
    return max_us;
}

static esp_err_t read_slave_byte_edge(uint8_t *value)
{
    uint32_t bit_time_us = swire_rmt_bit_time_us();
    uint32_t threshold_us = (g_cfg.bit0_low_us + g_cfg.bit1_low_us) / 2U;
    if (threshold_us == 0) {
        threshold_us = 1;
    }

    gpio_manual_begin();
    gpio_read_trigger();

    uint8_t out = 0;
    for (int bit = 0; bit < 8; bit++) {
        if (wait_for_level(0, bit_time_us * 3U) != ESP_OK) {
            gpio_manual_end();
            return ESP_ERR_TIMEOUT;
        }

        uint32_t low_us = measure_low_pulse_us(bit_time_us * 2U);
        bool bit_value = low_us > threshold_us;
        int shift = g_cfg.msb_first ? (7 - bit) : bit;
        if (bit_value) {
            out |= (uint8_t)(1U << shift);
        }

        (void)wait_for_level(1, bit_time_us * 2U);
    }

    gpio_manual_end();
    *value = out;
    return ESP_OK;
}

static esp_err_t read_slave_byte_gpio(uint8_t *value)
{
    uint32_t bit_time_us = swire_rmt_bit_time_us();
    uint32_t threshold_us = (g_cfg.bit0_low_us + g_cfg.bit1_low_us) / 2U;
    if (threshold_us == 0) {
        threshold_us = 1;
    }

    gpio_manual_begin();
    gpio_read_trigger();
    delay_us(g_cfg.sample_delay_us);

    uint8_t out = 0;
    for (int bit = 0; bit < 8; bit++) {
        uint32_t low_us = 0;
        for (uint32_t elapsed = 0; elapsed < bit_time_us; elapsed++) {
            if (swire_rmt_read_level() == 0) {
                low_us++;
            }
            delay_us(1);
        }

        if (low_us > threshold_us) {
            int shift = g_cfg.msb_first ? (7 - bit) : bit;
            out |= (uint8_t)(1U << shift);
        }
    }

    gpio_manual_end();
    *value = out;
    return ESP_OK;
}

static esp_err_t read_slave_byte_with_fallback(uint8_t *value)
{
    // Edge decoding is kept for future diagnostics, but do not attempt it in
    // normal transactions: a timeout after its read trigger would advance the
    // target stream before the fixed sampler fallback runs.
    return read_slave_byte_gpio(value);
}

esp_err_t swire_rmt_read_slave_byte(uint8_t *value)
{
    if (value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(install_rmt(), SWIRE_RMT_TAG, "RMT not installed");

    if (SWIRE_FORCE_GPIO_RX || !g_rx_available) {
        return read_slave_byte_with_fallback(value);
    }

    drain_rx_queue();

    uint32_t bit_time = swire_rmt_bit_time_us();
    rmt_receive_config_t rx_config = {
        .signal_range_min_ns = 0,
        .signal_range_max_ns = bit_time * 16U * 1000U,
    };
    ESP_RETURN_ON_ERROR(rmt_receive(g_rx_channel, g_rx_symbols, sizeof(g_rx_symbols), &rx_config),
                        SWIRE_RMT_TAG,
                        "RMT receive start failed");

    rmt_symbol_word_t slot[2] = {0};
    size_t slot_symbols = 0;
    append_read_slot(slot, &slot_symbols);
    esp_err_t err = tx_symbols(slot, slot_symbols);

    rmt_rx_done_event_data_t rx_data = {0};
    if (xQueueReceive(g_rx_queue, &rx_data, pdMS_TO_TICKS(SWIRE_RX_TIMEOUT_MS)) != pdTRUE) {
        reset_rx_channel();
        return ESP_ERR_TIMEOUT;
    }

    if (err != ESP_OK) {
        return err;
    }

    return decode_read_byte(rx_data.received_symbols, rx_data.num_symbols, value);
}

esp_err_t swire_rmt_read_frame(uint32_t addr, uint8_t address_len, uint8_t *bytes, size_t count)
{
    if (bytes == NULL || count == 0 || (address_len != 2 && address_len != 3)) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(tx_frame_prefix(addr, address_len, true), SWIRE_RMT_TAG, "read prefix failed");

    esp_err_t read_err = ESP_OK;
    for (size_t i = 0; i < count; i++) {
        read_err = swire_rmt_read_slave_byte(&bytes[i]);
        if (read_err != ESP_OK) {
            break;
        }
    }

    esp_err_t end_err = tx_frame_end();
    return read_err != ESP_OK ? read_err : end_err;
}
