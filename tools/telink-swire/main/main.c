#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "swire_rmt.h"

#define APP_TAG "telink-swire"
#define LINE_BUF_SIZE 1024
#define MAX_BYTES 256
#define FLASH_PAGE_SIZE 256
#define FLASH_SECTOR_SIZE 4096

#define REG_MSPI_DATA 0x000c
#define REG_MSPI_CTRL 0x000d
#define REG_SWIRE_CLK_DIV 0x00b2
#define REG_SWIRE_ID 0x00b3
#define REG_CPU_CTRL 0x0602

#define MSPI_CTRL_CS 0x01
#define MSPI_CTRL_SDO 0x02
#define MSPI_CTRL_RD 0x08
#define SWIRE_FIFO_EN 0x80

#define SPI_FLASH_WRITE_ENABLE 0x06
#define SPI_FLASH_WRITE_STATUS 0x01
#define SPI_FLASH_READ_STATUS 0x05
#define SPI_FLASH_READ_JEDEC_ID 0x9f
#define SPI_FLASH_READ_DATA 0x03
#define SPI_FLASH_PAGE_PROGRAM 0x02
#define SPI_FLASH_SECTOR_ERASE 0x20
#define SPI_FLASH_CHIP_ERASE 0xc7

typedef struct {
    gpio_num_t swire_gpio;
    gpio_num_t swire_input_gpio;
    gpio_num_t reset_gpio;
    uint8_t address_len;
    bool msb_first;
    bool edge_sync_read;
    uint32_t bit0_low_us;
    uint32_t bit0_high_us;
    uint32_t bit1_low_us;
    uint32_t bit1_high_us;
    uint32_t sample_delay_us;
} swire_config_t;

static swire_config_t g_cfg = {
    .swire_gpio = GPIO_NUM_4,
    .swire_input_gpio = GPIO_NUM_4,
    .reset_gpio = GPIO_NUM_NC,
    .address_len = 3,
    .msb_first = true,
    .edge_sync_read = false,
    .bit0_low_us = 1,
    .bit0_high_us = 4,
    .bit1_low_us = 4,
    .bit1_high_us = 1,
    .sample_delay_us = 2,
};

static swire_rmt_config_t make_rmt_config(void)
{
    return (swire_rmt_config_t) {
        .gpio = g_cfg.swire_gpio,
        .input_gpio = g_cfg.swire_input_gpio,
        .bit0_low_us = g_cfg.bit0_low_us,
        .bit0_high_us = g_cfg.bit0_high_us,
        .bit1_low_us = g_cfg.bit1_low_us,
        .bit1_high_us = g_cfg.bit1_high_us,
        .sample_delay_us = g_cfg.sample_delay_us,
        .msb_first = g_cfg.msb_first,
        .edge_sync_read = g_cfg.edge_sync_read,
    };
}

static esp_err_t sync_swire_transport(void)
{
    swire_rmt_config_t rmt_cfg = make_rmt_config();
    swire_rmt_set_config(&rmt_cfg);
    return ESP_OK;
}

static void delay_us(uint32_t us)
{
    if (us > 0) {
        esp_rom_delay_us(us);
    }
}

static void swire_release(void)
{
    swire_rmt_release();
}

static void swire_drive_low(void)
{
    swire_rmt_drive_low();
}

static int swire_read_level(void)
{
    return swire_rmt_read_level();
}

static esp_err_t configure_swire_gpio(void)
{
    swire_rmt_config_t rmt_cfg = make_rmt_config();
    return swire_rmt_init(&rmt_cfg);
}

static esp_err_t configure_reset_gpio(void)
{
    if (g_cfg.reset_gpio == GPIO_NUM_NC) {
        return ESP_OK;
    }

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << g_cfg.reset_gpio,
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ESP_RETURN_ON_ERROR(gpio_config(&io), APP_TAG, "failed to configure reset GPIO");
    gpio_set_level(g_cfg.reset_gpio, 1);
    return ESP_OK;
}

static void swire_write_bit(bool bit)
{
    swire_drive_low();
    delay_us(bit ? g_cfg.bit1_low_us : g_cfg.bit0_low_us);
    swire_release();
    delay_us(bit ? g_cfg.bit1_high_us : g_cfg.bit0_high_us);
}

static bool swire_read_bit(void)
{
    swire_release();
    delay_us(g_cfg.sample_delay_us);
    bool bit = swire_read_level() != 0;
    delay_us(g_cfg.bit1_high_us);
    return bit;
}

static void swire_write_byte(uint8_t value)
{
    for (int bit = 0; bit < 8; bit++) {
        int shift = g_cfg.msb_first ? (7 - bit) : bit;
        swire_write_bit((value >> shift) & 1U);
    }
}

static uint8_t swire_read_byte(void)
{
    uint8_t value = 0;

    for (int bit = 0; bit < 8; bit++) {
        if (swire_read_bit()) {
            int shift = g_cfg.msb_first ? (7 - bit) : bit;
            value |= (uint8_t)(1U << shift);
        }
    }

    return value;
}

static uint32_t swire_bit_time_us(void)
{
    sync_swire_transport();
    return swire_rmt_bit_time_us();
}

static esp_err_t telink_write_bytes(uint32_t addr, const uint8_t *bytes, size_t count)
{
    if (bytes == NULL || count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    sync_swire_transport();
    return swire_rmt_write_frame(addr, g_cfg.address_len, bytes, count);
}

static esp_err_t telink_read_bytes(uint32_t addr, uint8_t *bytes, size_t count)
{
    if (bytes == NULL || count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    sync_swire_transport();
    return swire_rmt_read_frame(addr, g_cfg.address_len, bytes, count);
}

static esp_err_t telink_write_u8(uint32_t addr, uint8_t value)
{
    return telink_write_bytes(addr, &value, 1);
}

static esp_err_t telink_read_u8(uint32_t addr, uint8_t *value)
{
    return telink_read_bytes(addr, value, 1);
}

static esp_err_t telink_set_fifo(bool enable)
{
    return telink_write_u8(REG_SWIRE_ID, enable ? SWIRE_FIFO_EN : 0x00);
}

static esp_err_t telink_cpu_stop(void)
{
    return telink_write_u8(REG_CPU_CTRL, 0x05);
}

static esp_err_t telink_cpu_run(void)
{
    return telink_write_u8(REG_CPU_CTRL, 0x08);
}

static esp_err_t flash_wait_ready(uint32_t timeout_ms);

static esp_err_t flash_select(bool select)
{
    return telink_write_u8(REG_MSPI_CTRL, select ? 0x00 : MSPI_CTRL_CS);
}

static esp_err_t mspi_write_bytes(const uint8_t *bytes, size_t count)
{
    if (bytes == NULL || count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (count == 1) {
        return telink_write_u8(REG_MSPI_DATA, bytes[0]);
    }

    ESP_RETURN_ON_ERROR(telink_set_fifo(true), APP_TAG, "enable SWire FIFO failed");
    esp_err_t err = telink_write_bytes(REG_MSPI_DATA, bytes, count);
    esp_err_t fifo_err = telink_set_fifo(false);
    return err != ESP_OK ? err : fifo_err;
}

static esp_err_t mspi_write_each_byte(const uint8_t *bytes, size_t count)
{
    if (bytes == NULL || count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    for (size_t i = 0; i < count; i++) {
        ESP_RETURN_ON_ERROR(telink_write_u8(REG_MSPI_DATA, bytes[i]), APP_TAG, "MSPI byte write failed");
    }

    return ESP_OK;
}

static esp_err_t mspi_read_stream(uint8_t *bytes, size_t count)
{
    if (bytes == NULL || count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(telink_set_fifo(true), APP_TAG, "enable SWire FIFO failed");
    esp_err_t err = telink_read_bytes(REG_MSPI_DATA, bytes, count);
    esp_err_t fifo_err = telink_set_fifo(false);
    return err != ESP_OK ? err : fifo_err;
}

static esp_err_t flash_start_readback(void)
{
    const uint8_t readback_setup[] = {0x00, MSPI_CTRL_RD | MSPI_CTRL_SDO};
    return telink_write_bytes(REG_MSPI_DATA, readback_setup, sizeof(readback_setup));
}

static esp_err_t flash_write_enable(void)
{
    const uint8_t cmd = SPI_FLASH_WRITE_ENABLE;

    ESP_RETURN_ON_ERROR(flash_select(true), APP_TAG, "flash select failed");
    ESP_RETURN_ON_ERROR(mspi_write_bytes(&cmd, 1), APP_TAG, "flash write-enable command failed");
    return flash_select(false);
}

static esp_err_t flash_unlock(void)
{
    const uint8_t status_cmd[] = {SPI_FLASH_WRITE_STATUS, 0x00};

    ESP_RETURN_ON_ERROR(flash_write_enable(), APP_TAG, "flash write enable for unlock failed");
    ESP_RETURN_ON_ERROR(flash_select(true), APP_TAG, "flash select for unlock failed");
    ESP_RETURN_ON_ERROR(mspi_write_each_byte(status_cmd, sizeof(status_cmd)), APP_TAG, "flash status unlock command failed");
    ESP_RETURN_ON_ERROR(flash_select(false), APP_TAG, "flash deselect after unlock failed");
    return flash_wait_ready(1000);
}

static esp_err_t flash_read_response(uint8_t cmd, uint8_t *bytes, size_t count)
{
    ESP_RETURN_ON_ERROR(flash_select(true), APP_TAG, "flash select failed");
    ESP_RETURN_ON_ERROR(mspi_write_bytes(&cmd, 1), APP_TAG, "flash command failed");
    ESP_RETURN_ON_ERROR(flash_start_readback(), APP_TAG, "flash readback setup failed");
    esp_err_t err = mspi_read_stream(bytes, count);
    esp_err_t deselect_err = flash_select(false);
    return err != ESP_OK ? err : deselect_err;
}

static esp_err_t flash_read_response_slow(uint8_t cmd, uint8_t *bytes, size_t count)
{
    if (bytes == NULL || count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(flash_select(true), APP_TAG, "flash select failed");
    ESP_RETURN_ON_ERROR(mspi_write_bytes(&cmd, 1), APP_TAG, "flash command failed");

    for (size_t i = 0; i < count; i++) {
        ESP_RETURN_ON_ERROR(telink_write_u8(REG_MSPI_DATA, 0x00), APP_TAG, "MSPI dummy write failed");
        ESP_RETURN_ON_ERROR(telink_write_u8(REG_MSPI_CTRL, MSPI_CTRL_RD | MSPI_CTRL_SDO), APP_TAG, "MSPI read cycle failed");
        ESP_RETURN_ON_ERROR(telink_read_u8(REG_MSPI_DATA, &bytes[i]), APP_TAG, "MSPI data read failed");
    }

    return flash_select(false);
}

static esp_err_t flash_read_status(uint8_t *status)
{
    return flash_read_response(SPI_FLASH_READ_STATUS, status, 1);
}

static esp_err_t flash_wait_ready(uint32_t timeout_ms)
{
    uint32_t elapsed = 0;
    uint8_t status = 0xff;

    while (elapsed <= timeout_ms) {
        ESP_RETURN_ON_ERROR(flash_read_status(&status), APP_TAG, "flash status read failed");
        if ((status & 0x01) == 0) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
        elapsed += 5;
    }

    return ESP_ERR_TIMEOUT;
}

static void flash_addr_bytes(uint8_t *out, uint8_t cmd, uint32_t addr)
{
    out[0] = cmd;
    out[1] = (uint8_t)(addr >> 16);
    out[2] = (uint8_t)(addr >> 8);
    out[3] = (uint8_t)addr;
}

static esp_err_t flash_read_data(uint32_t addr, uint8_t *bytes, size_t count)
{
    uint8_t header[4] = {0};
    flash_addr_bytes(header, SPI_FLASH_READ_DATA, addr);

    ESP_RETURN_ON_ERROR(flash_select(true), APP_TAG, "flash select failed");
    ESP_RETURN_ON_ERROR(mspi_write_each_byte(header, sizeof(header)), APP_TAG, "flash read header failed");
    ESP_RETURN_ON_ERROR(flash_start_readback(), APP_TAG, "flash readback setup failed");
    esp_err_t err = mspi_read_stream(bytes, count);
    esp_err_t deselect_err = flash_select(false);
    return err != ESP_OK ? err : deselect_err;
}

static esp_err_t flash_program_page(uint32_t addr, const uint8_t *bytes, size_t count)
{
    uint8_t header[4] = {0};
    flash_addr_bytes(header, SPI_FLASH_PAGE_PROGRAM, addr);

    ESP_RETURN_ON_ERROR(flash_wait_ready(1000), APP_TAG, "flash busy before write");
    ESP_RETURN_ON_ERROR(flash_unlock(), APP_TAG, "flash unlock before write failed");
    ESP_RETURN_ON_ERROR(flash_write_enable(), APP_TAG, "flash write enable failed");
    ESP_RETURN_ON_ERROR(flash_select(true), APP_TAG, "flash select failed");
    ESP_RETURN_ON_ERROR(mspi_write_each_byte(header, sizeof(header)), APP_TAG, "flash write header failed");
    ESP_RETURN_ON_ERROR(mspi_write_bytes(bytes, count), APP_TAG, "flash write payload failed");
    ESP_RETURN_ON_ERROR(flash_select(false), APP_TAG, "flash deselect failed");
    return flash_wait_ready(1000);
}

static esp_err_t flash_erase_sector(uint32_t addr)
{
    uint8_t header[4] = {0};
    flash_addr_bytes(header, SPI_FLASH_SECTOR_ERASE, addr & ~(FLASH_SECTOR_SIZE - 1U));

    ESP_RETURN_ON_ERROR(flash_wait_ready(1000), APP_TAG, "flash busy before erase");
    ESP_RETURN_ON_ERROR(flash_unlock(), APP_TAG, "flash unlock before erase failed");
    ESP_RETURN_ON_ERROR(flash_write_enable(), APP_TAG, "flash write enable failed");
    ESP_RETURN_ON_ERROR(flash_select(true), APP_TAG, "flash select failed");
    ESP_RETURN_ON_ERROR(mspi_write_each_byte(header, sizeof(header)), APP_TAG, "flash sector erase command failed");
    ESP_RETURN_ON_ERROR(flash_select(false), APP_TAG, "flash deselect failed");
    return flash_wait_ready(5000);
}

static esp_err_t flash_erase_chip(void)
{
    const uint8_t cmd = SPI_FLASH_CHIP_ERASE;

    ESP_RETURN_ON_ERROR(flash_wait_ready(1000), APP_TAG, "flash busy before chip erase");
    ESP_RETURN_ON_ERROR(flash_unlock(), APP_TAG, "flash unlock before chip erase failed");
    ESP_RETURN_ON_ERROR(flash_write_enable(), APP_TAG, "flash write enable failed");
    ESP_RETURN_ON_ERROR(flash_select(true), APP_TAG, "flash select failed");
    ESP_RETURN_ON_ERROR(mspi_write_bytes(&cmd, 1), APP_TAG, "flash chip erase command failed");
    ESP_RETURN_ON_ERROR(flash_select(false), APP_TAG, "flash deselect failed");
    return flash_wait_ready(120000);
}

static void swire_break_condition(uint32_t low_us)
{
    swire_drive_low();
    delay_us(low_us);
    swire_release();
    delay_us(100);
}

static esp_err_t target_reset_pulse(uint32_t low_ms)
{
    if (g_cfg.reset_gpio == GPIO_NUM_NC) {
        return ESP_ERR_INVALID_STATE;
    }

    gpio_set_level(g_cfg.reset_gpio, 0);
    vTaskDelay(pdMS_TO_TICKS(low_ms));
    gpio_set_level(g_cfg.reset_gpio, 1);
    return ESP_OK;
}

static void target_reset(uint32_t low_ms)
{
    esp_err_t err = target_reset_pulse(low_ms);
    if (err != ESP_OK) {
        printf("ERR reset GPIO is disabled\r\n");
        return;
    }

    vTaskDelay(pdMS_TO_TICKS(10));
    printf("OK reset %" PRIu32 "ms\r\n", low_ms);
}

static char *skip_ws(char *s)
{
    while (*s != '\0' && isspace((unsigned char)*s)) {
        s++;
    }
    return s;
}

static char *next_token(char **cursor)
{
    char *start = skip_ws(*cursor);
    if (*start == '\0') {
        *cursor = start;
        return NULL;
    }

    char *end = start;
    while (*end != '\0' && !isspace((unsigned char)*end)) {
        end++;
    }

    if (*end != '\0') {
        *end++ = '\0';
    }

    *cursor = end;
    return start;
}

static bool parse_u32(const char *token, uint32_t *out)
{
    if (token == NULL || *token == '\0') {
        return false;
    }

    errno = 0;
    char *end = NULL;
    unsigned long value = strtoul(token, &end, 0);
    if (errno != 0 || end == token || *end != '\0' || value > UINT32_MAX) {
        return false;
    }

    *out = (uint32_t)value;
    return true;
}

static bool parse_gpio(const char *token, gpio_num_t *out)
{
    uint32_t value = 0;
    if (!parse_u32(token, &value) || value >= GPIO_NUM_MAX) {
        return false;
    }

    *out = (gpio_num_t)value;
    return true;
}

static bool parse_byte(const char *token, uint8_t *out)
{
    if (token == NULL || *token == '\0') {
        return false;
    }

    errno = 0;
    char *end = NULL;
    const char *start = token;
    if (start[0] == '0' && (start[1] == 'x' || start[1] == 'X')) {
        start += 2;
    }

    unsigned long value = strtoul(start, &end, 16);
    if (errno != 0 || end == start || *end != '\0' || value > 0xff) {
        return false;
    }

    *out = (uint8_t)value;
    return true;
}

static void print_help(void)
{
    puts("ESP32 Telink SWire adapter");
    puts("Commands:");
    puts("  help");
    puts("  status");
    puts("  chip tlsr825x|tlsr826x");
    puts("  bitorder lsb|msb");
    puts("  readmode fixed|edge");
    puts("  preset normal|slow|slower|debug|ultra");
    puts("  pin swire <gpio>");
    puts("  pin sws <gpio>");
    puts("  pin reset <gpio|none>");
    puts("  timing <0_low_us> <0_high_us> <1_low_us> <1_high_us> <sample_us>");
    puts("  break [low_us]");
    puts("  reset [low_ms]");
    puts("  activate [reset_ms] [window_ms]");
    puts("  cpu stop|run");
    puts("  level");
    puts("  sws-test [pulses] [low_ms] [high_ms]");
    puts("  sws-rx-test");
    puts("  sws-rx-scan");
    puts("  sws-read <addr> <count>");
    puts("  sws-write <addr> <hex-byte> [hex-byte...]");
    puts("  sws-echo [addr] [hex-byte]");
    puts("  sws-probe");
    puts("  write <hex-byte> [hex-byte...]");
    puts("  read <count>");
    puts("  xfer <read-count> <hex-byte> [hex-byte...]");
    puts("  flash id");
    puts("  flash id-slow");
    puts("  flash id-scan");
    puts("  flash id-variants");
    puts("  flash status");
    puts("  flash wren-test");
    puts("  flash read <addr> <count>");
    puts("  flash write <addr> <hex-byte> [hex-byte...]");
    puts("  flash erase-sector <addr>");
    puts("  flash erase-chip");
    puts("Responses are ASCII: OK, ERR, DATA <hex bytes>.");
}

static void print_status(void)
{
    printf("OK chip=tlsr82%cx addr_len=%u bitorder=%s readmode=%s swire_gpio=%d sws_gpio=%d reset_gpio=%d timing=%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 " sample=%" PRIu32 "\r\n",
           g_cfg.address_len == 3 ? '5' : '6',
           g_cfg.address_len,
           g_cfg.msb_first ? "msb" : "lsb",
           g_cfg.edge_sync_read ? "edge" : "fixed",
           g_cfg.swire_gpio,
           g_cfg.swire_input_gpio,
           g_cfg.reset_gpio,
           g_cfg.bit0_low_us,
           g_cfg.bit0_high_us,
           g_cfg.bit1_low_us,
           g_cfg.bit1_high_us,
           g_cfg.sample_delay_us);
}

static size_t parse_bytes(char **cursor, uint8_t *bytes, size_t max_len)
{
    size_t count = 0;
    char *token = NULL;

    while ((token = next_token(cursor)) != NULL) {
        if (count >= max_len || !parse_byte(token, &bytes[count])) {
            return SIZE_MAX;
        }
        count++;
    }

    return count;
}

static void print_data(const uint8_t *bytes, size_t count)
{
    printf("DATA");
    for (size_t i = 0; i < count; i++) {
        printf(" %02X", bytes[i]);
    }
    printf("\r\n");
}

static uint8_t reverse_bits_u8(uint8_t value)
{
    value = (uint8_t)(((value & 0xf0U) >> 4) | ((value & 0x0fU) << 4));
    value = (uint8_t)(((value & 0xccU) >> 2) | ((value & 0x33U) << 2));
    value = (uint8_t)(((value & 0xaaU) >> 1) | ((value & 0x55U) << 1));
    return value;
}

static void print_flash_id_variants(const uint8_t bytes[3])
{
    printf("DATA raw %02X %02X %02X\r\n", bytes[0], bytes[1], bytes[2]);
    printf("DATA reversed-bits %02X %02X %02X\r\n",
           reverse_bits_u8(bytes[0]),
           reverse_bits_u8(bytes[1]),
           reverse_bits_u8(bytes[2]));
    printf("DATA rotate-left %02X %02X %02X\r\n", bytes[1], bytes[2], bytes[0]);
    printf("DATA rotate-right %02X %02X %02X\r\n", bytes[2], bytes[0], bytes[1]);
}

static void handle_pin(char *args)
{
    char *target = next_token(&args);
    char *value = next_token(&args);

    if (target == NULL || value == NULL) {
        printf("ERR usage: pin swire <gpio> | pin sws <gpio> | pin reset <gpio|none>\r\n");
        return;
    }

    if (strcmp(target, "swire") == 0) {
        gpio_num_t gpio = GPIO_NUM_NC;
        if (!parse_gpio(value, &gpio)) {
            printf("ERR invalid SWire GPIO\r\n");
            return;
        }

        g_cfg.swire_gpio = gpio;
        if (configure_swire_gpio() != ESP_OK) {
            printf("ERR failed to configure SWire GPIO\r\n");
            return;
        }
        printf("OK swire_gpio=%d\r\n", g_cfg.swire_gpio);
        return;
    }

    if (strcmp(target, "sws") == 0) {
        gpio_num_t gpio = GPIO_NUM_NC;
        if (!parse_gpio(value, &gpio)) {
            printf("ERR invalid SWS GPIO\r\n");
            return;
        }

        g_cfg.swire_input_gpio = gpio;
        sync_swire_transport();
        if (swire_rmt_configure_input_gpio(g_cfg.swire_input_gpio) != ESP_OK) {
            printf("ERR failed to configure SWS GPIO\r\n");
            return;
        }
        printf("OK sws_gpio=%d\r\n", g_cfg.swire_input_gpio);
        return;
    }

    if (strcmp(target, "reset") == 0) {
        if (strcmp(value, "none") == 0) {
            g_cfg.reset_gpio = GPIO_NUM_NC;
            printf("OK reset_gpio=none\r\n");
            return;
        }

        gpio_num_t gpio = GPIO_NUM_NC;
        if (!parse_gpio(value, &gpio)) {
            printf("ERR invalid reset GPIO\r\n");
            return;
        }

        g_cfg.reset_gpio = gpio;
        if (configure_reset_gpio() != ESP_OK) {
            printf("ERR failed to configure reset GPIO\r\n");
            return;
        }
        printf("OK reset_gpio=%d\r\n", g_cfg.reset_gpio);
        return;
    }

    printf("ERR unknown pin target\r\n");
}

static void handle_timing(char *args)
{
    uint32_t values[5] = {0};
    for (size_t i = 0; i < 5; i++) {
        char *token = next_token(&args);
        if (!parse_u32(token, &values[i])) {
            printf("ERR usage: timing <0_low_us> <0_high_us> <1_low_us> <1_high_us> <sample_us>\r\n");
            return;
        }
    }

    g_cfg.bit0_low_us = values[0];
    g_cfg.bit0_high_us = values[1];
    g_cfg.bit1_low_us = values[2];
    g_cfg.bit1_high_us = values[3];
    g_cfg.sample_delay_us = values[4];
    print_status();
}

static void handle_write(char *args)
{
    uint8_t bytes[MAX_BYTES] = {0};
    size_t count = parse_bytes(&args, bytes, MAX_BYTES);

    if (count == SIZE_MAX || count == 0) {
        printf("ERR usage: write <hex-byte> [hex-byte...]\r\n");
        return;
    }

    for (size_t i = 0; i < count; i++) {
        swire_write_byte(bytes[i]);
    }
    printf("OK wrote=%zu\r\n", count);
}

static void handle_read(char *args)
{
    uint32_t count = 0;
    if (!parse_u32(next_token(&args), &count) || count == 0 || count > MAX_BYTES) {
        printf("ERR usage: read <1-%u>\r\n", MAX_BYTES);
        return;
    }

    uint8_t bytes[MAX_BYTES] = {0};
    for (uint32_t i = 0; i < count; i++) {
        bytes[i] = swire_read_byte();
    }
    print_data(bytes, count);
}

static void handle_xfer(char *args)
{
    uint32_t read_count = 0;
    if (!parse_u32(next_token(&args), &read_count) || read_count > MAX_BYTES) {
        printf("ERR usage: xfer <read-count> <hex-byte> [hex-byte...]\r\n");
        return;
    }

    uint8_t bytes[MAX_BYTES] = {0};
    size_t write_count = parse_bytes(&args, bytes, MAX_BYTES);
    if (write_count == SIZE_MAX) {
        printf("ERR invalid write byte\r\n");
        return;
    }

    for (size_t i = 0; i < write_count; i++) {
        swire_write_byte(bytes[i]);
    }

    for (uint32_t i = 0; i < read_count; i++) {
        bytes[i] = swire_read_byte();
    }
    print_data(bytes, read_count);
}

static void handle_chip(char *args)
{
    char *family = next_token(&args);

    if (family == NULL) {
        printf("ERR usage: chip tlsr825x|tlsr826x\r\n");
        return;
    }

    if (strcmp(family, "tlsr825x") == 0 || strcmp(family, "825x") == 0) {
        g_cfg.address_len = 3;
    } else if (strcmp(family, "tlsr826x") == 0 || strcmp(family, "826x") == 0) {
        g_cfg.address_len = 2;
    } else {
        printf("ERR usage: chip tlsr825x|tlsr826x\r\n");
        return;
    }

    print_status();
}

static void handle_bitorder(char *args)
{
    char *order = next_token(&args);

    if (order == NULL) {
        printf("ERR usage: bitorder lsb|msb\r\n");
        return;
    }

    if (strcmp(order, "lsb") == 0) {
        g_cfg.msb_first = false;
    } else if (strcmp(order, "msb") == 0) {
        g_cfg.msb_first = true;
    } else {
        printf("ERR usage: bitorder lsb|msb\r\n");
        return;
    }

    print_status();
}

static void handle_readmode(char *args)
{
    char *mode = next_token(&args);

    if (mode == NULL) {
        printf("ERR usage: readmode fixed|edge\r\n");
        return;
    }

    if (strcmp(mode, "fixed") == 0) {
        g_cfg.edge_sync_read = false;
    } else if (strcmp(mode, "edge") == 0) {
        g_cfg.edge_sync_read = true;
    } else {
        printf("ERR usage: readmode fixed|edge\r\n");
        return;
    }

    print_status();
}

static void handle_preset(char *args)
{
    char *preset = next_token(&args);

    if (preset == NULL) {
        printf("ERR usage: preset normal|slow|slower|debug|ultra\r\n");
        return;
    }

    if (strcmp(preset, "normal") == 0) {
        g_cfg.bit0_low_us = 1;
        g_cfg.bit0_high_us = 4;
        g_cfg.bit1_low_us = 4;
        g_cfg.bit1_high_us = 1;
        g_cfg.sample_delay_us = 2;
    } else if (strcmp(preset, "slow") == 0) {
        g_cfg.bit0_low_us = 2;
        g_cfg.bit0_high_us = 5;
        g_cfg.bit1_low_us = 5;
        g_cfg.bit1_high_us = 2;
        g_cfg.sample_delay_us = 3;
    } else if (strcmp(preset, "slower") == 0) {
        g_cfg.bit0_low_us = 4;
        g_cfg.bit0_high_us = 10;
        g_cfg.bit1_low_us = 10;
        g_cfg.bit1_high_us = 4;
        g_cfg.sample_delay_us = 6;
    } else if (strcmp(preset, "debug") == 0) {
        g_cfg.bit0_low_us = 10;
        g_cfg.bit0_high_us = 40;
        g_cfg.bit1_low_us = 40;
        g_cfg.bit1_high_us = 10;
        g_cfg.sample_delay_us = 20;
    } else if (strcmp(preset, "ultra") == 0) {
        g_cfg.bit0_low_us = 20;
        g_cfg.bit0_high_us = 80;
        g_cfg.bit1_low_us = 80;
        g_cfg.bit1_high_us = 20;
        g_cfg.sample_delay_us = 40;
    } else {
        printf("ERR usage: preset normal|slow|slower|debug|ultra\r\n");
        return;
    }

    print_status();
}

static void handle_cpu(char *args)
{
    char *action = next_token(&args);
    esp_err_t err = ESP_OK;

    if (action == NULL) {
        printf("ERR usage: cpu stop|run\r\n");
        return;
    }

    if (strcmp(action, "stop") == 0) {
        err = telink_cpu_stop();
    } else if (strcmp(action, "run") == 0) {
        err = telink_cpu_run();
    } else {
        printf("ERR usage: cpu stop|run\r\n");
        return;
    }

    printf("%s cpu %s\r\n", err == ESP_OK ? "OK" : "ERR", action);
}

static void handle_activate(char *args)
{
    uint32_t reset_ms = 10;
    uint32_t window_ms = 100;
    char *token = next_token(&args);

    if (token != NULL && !parse_u32(token, &reset_ms)) {
        printf("ERR usage: activate [reset_ms] [window_ms]\r\n");
        return;
    }

    token = next_token(&args);
    if (token != NULL && !parse_u32(token, &window_ms)) {
        printf("ERR usage: activate [reset_ms] [window_ms]\r\n");
        return;
    }

    if (g_cfg.reset_gpio != GPIO_NUM_NC) {
        target_reset_pulse(reset_ms);
    } else {
        printf("No reset pin configured. Power cycle target (unplug and replug 12V) NOW!\r\n");
        if (window_ms < 3000) {
            window_ms = 3000;
        }
    }

    swire_break_condition(200);

    uint32_t attempts = 0;
    int64_t end_time_us = esp_timer_get_time() + ((int64_t)window_ms * 1000);
    while (esp_timer_get_time() < end_time_us) {
        telink_cpu_stop();
        attempts++;
    }

    esp_err_t clk_err = telink_write_u8(REG_SWIRE_CLK_DIV, 50);

    printf("OK activate reset=%" PRIu32 "ms break=200us window=%" PRIu32 "ms stops=%" PRIu32 " swire_clk_div=%s\r\n",
           reset_ms,
           window_ms,
           attempts,
           clk_err == ESP_OK ? "50" : "ERR");
}

static void handle_sws_test(char *args)
{
    uint32_t pulses = 20;
    uint32_t low_ms = 50;
    uint32_t high_ms = 50;
    char *token = next_token(&args);

    if (token != NULL && !parse_u32(token, &pulses)) {
        printf("ERR usage: sws-test [pulses] [low_ms] [high_ms]\r\n");
        return;
    }

    token = next_token(&args);
    if (token != NULL && !parse_u32(token, &low_ms)) {
        printf("ERR usage: sws-test [pulses] [low_ms] [high_ms]\r\n");
        return;
    }

    token = next_token(&args);
    if (token != NULL && !parse_u32(token, &high_ms)) {
        printf("ERR usage: sws-test [pulses] [low_ms] [high_ms]\r\n");
        return;
    }

    swire_release();
    vTaskDelay(pdMS_TO_TICKS(high_ms));
    int idle_level = swire_read_level();
    uint32_t sense_low_count = 0;

    for (uint32_t i = 0; i < pulses; i++) {
        swire_drive_low();
        vTaskDelay(pdMS_TO_TICKS(1));
        if (swire_read_level() == 0) {
            sense_low_count++;
        }
        vTaskDelay(pdMS_TO_TICKS(low_ms));
        swire_release();
        vTaskDelay(pdMS_TO_TICKS(high_ms));
    }

    printf("OK sws-test swm=%d sws=%d idle=%d sense_low=%" PRIu32 "/%" PRIu32 " low=%" PRIu32 "ms high=%" PRIu32 "ms\r\n",
           g_cfg.swire_gpio,
           g_cfg.swire_input_gpio,
           idle_level,
           sense_low_count,
           pulses,
           low_ms,
           high_ms);
}

static void handle_sws_rx_test(void)
{
    uint32_t pulses[32] = {0};
    size_t pulse_count = 0;
    sync_swire_transport();
    esp_err_t err = swire_rmt_debug_read_frame(REG_CPU_CTRL, g_cfg.address_len, pulses, 32, &pulse_count);

    if (err == ESP_ERR_NOT_SUPPORTED) {
        printf("ERR RMT RX unavailable; input gpio=%d level=%d\r\n",
               g_cfg.swire_input_gpio,
               swire_read_level());
        return;
    }

    if (err != ESP_OK) {
        printf("ERR sws-rx-test failed 0x%x input gpio=%d level=%d\r\n",
               err,
               g_cfg.swire_input_gpio,
               swire_read_level());
        return;
    }

    printf("DATA pulses=%zu", pulse_count);
    for (size_t i = 0; i < pulse_count; i++) {
        printf(" %" PRIu32, pulses[i]);
    }
    printf("\r\n");
}

static void handle_sws_rx_scan(void)
{
    swire_config_t saved = g_cfg;

    for (uint8_t addr_len = 2; addr_len <= 3; addr_len++) {
        for (int msb = 0; msb <= 1; msb++) {
            g_cfg.address_len = addr_len;
            g_cfg.msb_first = msb != 0;
            sync_swire_transport();

            uint32_t pulses[32] = {0};
            size_t pulse_count = 0;
            esp_err_t err = swire_rmt_debug_read_frame(REG_CPU_CTRL, g_cfg.address_len, pulses, 32, &pulse_count);
            printf("DATA addr_len=%u bitorder=%s err=0x%x pulses=%zu",
                   addr_len,
                   g_cfg.msb_first ? "msb" : "lsb",
                   err,
                   pulse_count);
            for (size_t i = 0; i < pulse_count; i++) {
                printf(" %" PRIu32, pulses[i]);
            }
            printf("\r\n");
        }
    }

    g_cfg = saved;
    sync_swire_transport();
}

static void handle_sws_read(char *args)
{
    uint32_t addr = 0;
    uint32_t count = 0;

    if (!parse_u32(next_token(&args), &addr) ||
        !parse_u32(next_token(&args), &count) ||
        count == 0 ||
        count > MAX_BYTES) {
        printf("ERR usage: sws-read <addr> <1-%u>\r\n", MAX_BYTES);
        return;
    }

    uint8_t bytes[MAX_BYTES] = {0};
    esp_err_t err = telink_read_bytes(addr, bytes, count);
    if (err != ESP_OK) {
        printf("ERR sws-read failed 0x%x\r\n", err);
        return;
    }
    print_data(bytes, count);
}

static void handle_sws_write(char *args)
{
    uint32_t addr = 0;
    if (!parse_u32(next_token(&args), &addr)) {
        printf("ERR usage: sws-write <addr> <hex-byte> [hex-byte...]\r\n");
        return;
    }

    uint8_t bytes[MAX_BYTES] = {0};
    size_t count = parse_bytes(&args, bytes, MAX_BYTES);
    if (count == SIZE_MAX || count == 0) {
        printf("ERR usage: sws-write <addr> <hex-byte> [hex-byte...]\r\n");
        return;
    }

    esp_err_t err = telink_write_bytes(addr, bytes, count);
    if (err != ESP_OK) {
        printf("ERR sws-write failed 0x%x\r\n", err);
        return;
    }
    printf("OK sws-write addr=0x%06" PRIx32 " wrote=%zu\r\n", addr, count);
}

static void handle_sws_echo(char *args)
{
    uint32_t addr = 0x840000;
    uint32_t value = 0xa5;
    char *token = next_token(&args);

    if (token != NULL && !parse_u32(token, &addr)) {
        printf("ERR usage: sws-echo [addr] [hex-byte]\r\n");
        return;
    }

    token = next_token(&args);
    if (token != NULL && !parse_u32(token, &value)) {
        printf("ERR usage: sws-echo [addr] [hex-byte]\r\n");
        return;
    }

    uint8_t write_value = (uint8_t)value;
    uint8_t read_value = 0;
    esp_err_t err = telink_write_u8(addr, write_value);
    if (err != ESP_OK) {
        printf("ERR sws-echo write failed 0x%x addr=0x%06" PRIx32 "\r\n", err, addr);
        return;
    }

    uint32_t pulses[32] = {0};
    size_t pulse_count = 0;
    sync_swire_transport();
    err = swire_rmt_debug_read_frame(addr, g_cfg.address_len, pulses, 32, &pulse_count);
    if (err == ESP_OK) {
        printf("DATA echo-pulses=%zu", pulse_count);
        for (size_t i = 0; i < pulse_count; i++) {
            printf(" %" PRIu32, pulses[i]);
        }
        printf("\r\n");
    } else {
        printf("ERR sws-echo pulse read failed 0x%x addr=0x%06" PRIx32 "\r\n", err, addr);
    }

    err = telink_read_u8(addr, &read_value);
    if (err != ESP_OK) {
        printf("ERR sws-echo read failed 0x%x addr=0x%06" PRIx32 "\r\n", err, addr);
        return;
    }

    printf("DATA addr=0x%06" PRIx32 " wrote=%02X read=%02X\r\n", addr, write_value, read_value);
}

static void handle_sws_probe(void)
{
    const uint8_t patterns[] = {0x00, 0x80};

    for (size_t i = 0; i < sizeof(patterns); i++) {
        uint8_t read_value = 0;
        esp_err_t err = telink_write_u8(REG_SWIRE_ID, patterns[i]);
        if (err != ESP_OK) {
            printf("ERR sws-probe write failed 0x%x pattern=%02X\r\n", err, patterns[i]);
            break;
        }

        err = telink_read_u8(REG_SWIRE_ID, &read_value);
        if (err != ESP_OK) {
            printf("ERR sws-probe read failed 0x%x pattern=%02X\r\n", err, patterns[i]);
            break;
        }

        printf("DATA reg=0x%04X wrote=%02X read=%02X\r\n", REG_SWIRE_ID, patterns[i], read_value);
    }

    (void)telink_write_u8(REG_SWIRE_ID, 0x00);
}

static void handle_flash_read(char *args)
{
    uint32_t addr = 0;
    uint32_t count = 0;

    if (!parse_u32(next_token(&args), &addr) ||
        !parse_u32(next_token(&args), &count) ||
        count == 0 ||
        count > MAX_BYTES) {
        printf("ERR usage: flash read <addr> <1-%u>\r\n", MAX_BYTES);
        return;
    }

    uint8_t bytes[MAX_BYTES] = {0};
    esp_err_t err = flash_read_data(addr, bytes, count);
    if (err != ESP_OK) {
        printf("ERR flash read failed 0x%x\r\n", err);
        return;
    }
    print_data(bytes, count);
}

static void handle_flash_write(char *args)
{
    uint32_t addr = 0;
    if (!parse_u32(next_token(&args), &addr)) {
        printf("ERR usage: flash write <addr> <hex-byte> [hex-byte...]\r\n");
        return;
    }

    uint8_t bytes[MAX_BYTES] = {0};
    size_t count = parse_bytes(&args, bytes, MAX_BYTES);
    if (count == SIZE_MAX || count == 0) {
        printf("ERR usage: flash write <addr> <hex-byte> [hex-byte...]\r\n");
        return;
    }

    size_t offset = 0;
    while (offset < count) {
        uint32_t page_remaining = FLASH_PAGE_SIZE - ((addr + offset) & (FLASH_PAGE_SIZE - 1U));
        size_t chunk = count - offset;
        if (chunk > page_remaining) {
            chunk = page_remaining;
        }

        esp_err_t err = flash_program_page(addr + offset, &bytes[offset], chunk);
        if (err != ESP_OK) {
            printf("ERR flash write failed at 0x%06" PRIx32 " err=0x%x\r\n", addr + (uint32_t)offset, err);
            return;
        }
        offset += chunk;
    }

    printf("OK flash wrote=%zu addr=0x%06" PRIx32 "\r\n", count, addr);
}

static void handle_flash(char *args)
{
    char *action = next_token(&args);
    uint8_t bytes[MAX_BYTES] = {0};
    esp_err_t err = ESP_OK;

    if (action == NULL) {
        printf("ERR usage: flash id|id-slow|id-scan|id-variants|status|read|write|erase-sector|erase-chip\r\n");
        return;
    }

    if (strcmp(action, "id") == 0) {
        err = flash_read_response(SPI_FLASH_READ_JEDEC_ID, bytes, 3);
        if (err == ESP_OK) {
            print_data(bytes, 3);
        }
    } else if (strcmp(action, "id-slow") == 0) {
        err = flash_read_response_slow(SPI_FLASH_READ_JEDEC_ID, bytes, 3);
        if (err == ESP_OK) {
            print_data(bytes, 3);
        }
    } else if (strcmp(action, "id-variants") == 0) {
        err = flash_read_response(SPI_FLASH_READ_JEDEC_ID, bytes, 3);
        if (err == ESP_OK) {
            print_flash_id_variants(bytes);
        }
    } else if (strcmp(action, "id-scan") == 0) {
        uint32_t saved_sample = g_cfg.sample_delay_us;
        uint32_t bit_time_us = swire_bit_time_us();
        if (bit_time_us < 2) {
            bit_time_us = 2;
        }

        for (uint32_t sample = 1; sample < bit_time_us; sample++) {
            g_cfg.sample_delay_us = sample;
            memset(bytes, 0, 3);
            err = flash_read_response(SPI_FLASH_READ_JEDEC_ID, bytes, 3);
            if (err == ESP_OK) {
                printf("DATA sample=%" PRIu32 " %02X %02X %02X\r\n", sample, bytes[0], bytes[1], bytes[2]);
            } else {
                printf("ERR sample=%" PRIu32 " flash id failed 0x%x\r\n", sample, err);
            }
        }

        g_cfg.sample_delay_us = saved_sample;
        return;
    } else if (strcmp(action, "status") == 0) {
        err = flash_read_status(bytes);
        if (err == ESP_OK) {
            print_data(bytes, 1);
        }
    } else if (strcmp(action, "wren-test") == 0) {
        uint8_t before = 0;
        uint8_t after = 0;
        err = flash_read_status(&before);
        if (err == ESP_OK) {
            err = flash_write_enable();
        }
        if (err == ESP_OK) {
            err = flash_read_status(&after);
        }
        if (err == ESP_OK) {
            printf("DATA before=%02X after=%02X wel=%u\r\n", before, after, (after >> 1) & 1U);
        } else {
            printf("ERR flash wren-test failed 0x%x\r\n", err);
        }
        return;
    } else if (strcmp(action, "read") == 0) {
        handle_flash_read(args);
        return;
    } else if (strcmp(action, "write") == 0) {
        handle_flash_write(args);
        return;
    } else if (strcmp(action, "erase-sector") == 0) {
        uint32_t addr = 0;
        if (!parse_u32(next_token(&args), &addr)) {
            printf("ERR usage: flash erase-sector <addr>\r\n");
            return;
        }
        err = flash_erase_sector(addr);
        if (err == ESP_OK) {
            printf("OK flash erase-sector addr=0x%06" PRIx32 "\r\n", addr & ~(FLASH_SECTOR_SIZE - 1U));
        }
    } else if (strcmp(action, "erase-chip") == 0) {
        err = flash_erase_chip();
        if (err == ESP_OK) {
            printf("OK flash erase-chip\r\n");
        }
    } else {
        printf("ERR usage: flash id|id-slow|id-scan|status|read|write|erase-sector|erase-chip\r\n");
        return;
    }

    if (err != ESP_OK) {
        printf("ERR flash %s failed 0x%x\r\n", action, err);
    }
}

static void handle_command(char *line)
{
    char *cursor = line;
    char *cmd = next_token(&cursor);

    if (cmd == NULL) {
        return;
    }

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        print_help();
    } else if (strcmp(cmd, "status") == 0) {
        print_status();
    } else if (strcmp(cmd, "chip") == 0) {
        handle_chip(cursor);
    } else if (strcmp(cmd, "bitorder") == 0) {
        handle_bitorder(cursor);
    } else if (strcmp(cmd, "readmode") == 0) {
        handle_readmode(cursor);
    } else if (strcmp(cmd, "preset") == 0) {
        handle_preset(cursor);
    } else if (strcmp(cmd, "pin") == 0) {
        handle_pin(cursor);
    } else if (strcmp(cmd, "timing") == 0) {
        handle_timing(cursor);
    } else if (strcmp(cmd, "break") == 0) {
        uint32_t low_us = 200;
        char *token = next_token(&cursor);
        if (token != NULL && !parse_u32(token, &low_us)) {
            printf("ERR usage: break [low_us]\r\n");
            return;
        }
        swire_break_condition(low_us);
        printf("OK break=%" PRIu32 "us\r\n", low_us);
    } else if (strcmp(cmd, "reset") == 0) {
        uint32_t low_ms = 10;
        char *token = next_token(&cursor);
        if (token != NULL && !parse_u32(token, &low_ms)) {
            printf("ERR usage: reset [low_ms]\r\n");
            return;
        }
        target_reset(low_ms);
    } else if (strcmp(cmd, "activate") == 0) {
        handle_activate(cursor);
    } else if (strcmp(cmd, "cpu") == 0) {
        handle_cpu(cursor);
    } else if (strcmp(cmd, "level") == 0) {
        printf("DATA %d\r\n", swire_read_level());
    } else if (strcmp(cmd, "sws-test") == 0) {
        handle_sws_test(cursor);
    } else if (strcmp(cmd, "sws-rx-test") == 0) {
        handle_sws_rx_test();
    } else if (strcmp(cmd, "sws-rx-scan") == 0) {
        handle_sws_rx_scan();
    } else if (strcmp(cmd, "sws-read") == 0) {
        handle_sws_read(cursor);
    } else if (strcmp(cmd, "sws-write") == 0) {
        handle_sws_write(cursor);
    } else if (strcmp(cmd, "sws-echo") == 0) {
        handle_sws_echo(cursor);
    } else if (strcmp(cmd, "sws-probe") == 0) {
        handle_sws_probe();
    } else if (strcmp(cmd, "write") == 0) {
        handle_write(cursor);
    } else if (strcmp(cmd, "read") == 0) {
        handle_read(cursor);
    } else if (strcmp(cmd, "xfer") == 0) {
        handle_xfer(cursor);
    } else if (strcmp(cmd, "flash") == 0) {
        handle_flash(cursor);
    } else {
        printf("ERR unknown command: %s\r\n", cmd);
    }
}

static void console_loop(void)
{
    char line[LINE_BUF_SIZE] = {0};
    size_t line_len = 0;
    bool prompt_pending = true;
    bool last_was_cr = false;

    while (true) {
        if (prompt_pending) {
            printf("> ");
            fflush(stdout);
            prompt_pending = false;
        }

        int ch = getchar();
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (ch == '\r' || ch == '\n') {
            if (ch == '\n' && last_was_cr) {
                last_was_cr = false;
                continue;
            }

            last_was_cr = ch == '\r';
            printf("\r\n");
            line[line_len] = '\0';
            if (line_len > 0) {
                handle_command(line);
            }
            line_len = 0;
            prompt_pending = true;
            continue;
        }

        last_was_cr = false;

        if (ch == '\b' || ch == 0x7f) {
            if (line_len > 0) {
                line_len--;
                printf("\b \b");
                fflush(stdout);
            }
            continue;
        }

        if (isprint((unsigned char)ch)) {
            if (line_len + 1 < sizeof(line)) {
                line[line_len++] = (char)ch;
                putchar(ch);
                fflush(stdout);
            } else {
                printf("\r\nERR command too long\r\n");
                line_len = 0;
                prompt_pending = true;
            }
        }
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(configure_swire_gpio());
    ESP_ERROR_CHECK(configure_reset_gpio());

    setvbuf(stdin, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);

    ESP_LOGI(APP_TAG, "ESP32 Telink SWire adapter ready");
    print_help();
    print_status();
    console_loop();
}
