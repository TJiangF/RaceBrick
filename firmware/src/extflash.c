/* External storage: SD NAND (HANHAIWEI HHW4GS60I-B1, SD 2.0 SPI mode).
 *
 * The card handles ECC, wear levelling and bad-block management internally, so
 * from the firmware side it is a plain 512-byte block device. This file keeps
 * the old SPI-NOR API (byte addresses, 4 KiB "sector erase") so the track /
 * session / race-log stores do not have to change:
 *   - read / write are byte addressed and split into 512-byte blocks
 *   - partial-block writes go through a one-block write-back cache, so the
 *     20-byte race samples do not cost a block read+write each
 *   - ext_flash_erase_sector() writes 0xFF over the first block of the sector,
 *     which is all the stores need to invalidate a record header (the card
 *     overwrites in place, no erase required)
 */
#include "extflash.h"
#include "config.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <stdlib.h>
#include "esp_heap_caps.h"

static const char *TAG = "sdcard";

#define SD_BLOCK        512
#define SD_INIT_HZ      100000          /* card init must run <= 400 kHz; try slower */
#define SD_TOKEN_READ   0xFE
#define SD_TOKEN_WRITE  0xFE
#define SD_RESP_ACCEPT  0x05

static spi_device_handle_t s_dev;
static bool     s_init;
static bool     s_failed;                /* card init already failed: don't retry */
static bool     s_bus_ready;
static bool     s_dev_ready;
static bool     s_scratch_ready;
static bool     s_hc;                   /* SDHC/SDXC: block addressing */
static uint32_t s_blocks;
static SemaphoreHandle_t s_lock;

/* DMA-capable scratch (internal RAM, 32-byte aligned). */
static uint8_t *s_tx;
static uint8_t *s_rx;
static uint8_t *s_blk;                 /* API-level block buffer */

/* One-block write-back cache for the streaming sample writes. */
static uint32_t s_wb_block = 0xFFFFFFFFu;
static uint8_t *s_wb;
static bool     s_wb_valid, s_wb_dirty;

static uint8_t s_one[8] __attribute__((aligned(4)));
static uint8_t s_one_rx[8] __attribute__((aligned(4)));

static bool sd_txrx(const uint8_t *tx, uint8_t *rx, int n) {
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = (size_t)n * 8;
    t.tx_buffer = tx;
    /* The DMA driver always needs an RX buffer; a NULL one makes it allocate
     * a private buffer, which fails once the DMA heap is tight. */
    t.rx_buffer = rx ? rx : s_one_rx;
    return spi_device_polling_transmit(s_dev, &t) == ESP_OK;
}

static uint8_t sd_byte(uint8_t v) {
    s_one[0] = v;
    sd_txrx(s_one, s_one_rx, 1);
    return s_one_rx[0];
}

static bool s_cs_hold;               /* bench: keep CS low across commands */
static bool s_cs_early_low;          /* DAT3 held low from boot */

/* DAT3 (CD) selects SPI mode at power-up, so pull it low before app_main
 * runs - the card has already been powered for a while by then. */
__attribute__((constructor)) static void sd_early_cs(void) {
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << EXT_FLASH_CS,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(EXT_FLASH_CS, 0);
    s_cs_early_low = true;
}

static void sd_cs(bool low) {
    if (!low && s_cs_hold) return;
    gpio_set_level(EXT_FLASH_CS, low ? 0 : 1);
}

/* SD CRC7 over the 5 command bytes, with the trailing stop bit. CMD0/CMD8
 * have well-known values (0x95 / 0x87) and come out of this automatically. */
static uint8_t crc7(const uint8_t *d, int n) {
    uint8_t crc = 0;
    for (int i = 0; i < n; i++) {
        uint8_t v = d[i];
        for (int b = 0; b < 8; b++) {
            crc <<= 1;
            if ((v & 0x80) ^ (crc & 0x80)) crc ^= 0x09;
            v <<= 1;
        }
    }
    return (uint8_t)((crc << 1) | 1);
}

static uint8_t sd_cmd_keep(uint8_t cmd, uint32_t arg, uint8_t *extra, int nextra,
                           bool keep_cs);

/* Send a command and clock the response back in ONE continuous transfer.
 * Reading byte-by-byte (one SPI transaction per byte) breaks the clock and the
 * card answers with garbage, so the response window is always a single burst.
 * Returns R1; extra/nextra receive the bytes that follow it (R3 / R7). */
static uint8_t sd_cmd_ex(uint8_t cmd, uint32_t arg, uint8_t *extra, int nextra) {
    return sd_cmd_keep(cmd, arg, extra, nextra, false);
}

/* Same, but optionally leaves CS low so the data block can follow. */
static uint8_t sd_cmd_keep(uint8_t cmd, uint32_t arg, uint8_t *extra, int nextra,
                           bool keep_cs) {
    /* SD SPI frame: start bit 0 + transmission bit 1 + 6-bit command index. */
    uint8_t tx[8] __attribute__((aligned(4))) = {
        (uint8_t)(0x40 | (cmd & 0x3F)), (uint8_t)(arg >> 24), (uint8_t)(arg >> 16),
        (uint8_t)(arg >> 8), (uint8_t)arg, 0xFF, 0xFF, 0xFF };
    tx[5] = crc7(tx, 5);                 /* this card checks every CRC */

    /* Framing proven on this card (see ext_flash_dbg_long): CS low, 2 ms
     * settle, command, then one continuous 32-byte response burst. Do NOT
     * clock with CS high before the frame - that makes the card answer every
     * command with "illegal command + CRC error". */
    sd_cs(true);
    vTaskDelay(pdMS_TO_TICKS(2));
    if (!sd_txrx(tx, s_rx, 6)) { sd_cs(false); return 0xFF; }

    enum { WIN = 32 };
    memset(s_tx, 0xFF, WIN);
    if (!sd_txrx(s_tx, s_rx, WIN)) { sd_cs(false); return 0xFF; }

    int idx = -1;
    for (int k = 0; k < WIN; k++) {
        if (!(s_rx[k] & 0x80)) { idx = k; break; }
    }
    if (idx < 0) { sd_cs(false); return 0xFF; }
    if (extra && nextra > 0) {
        for (int k = 0; k < nextra; k++)
            extra[k] = (idx + 1 + k < WIN) ? s_rx[idx + 1 + k] : 0xFF;
    }
    uint8_t r1 = s_rx[idx];
    if (!keep_cs) sd_cs(false);
    return r1;
}

static uint8_t sd_cmd(uint8_t cmd, uint32_t arg) {
    return sd_cmd_ex(cmd, arg, NULL, 0);
}

/* Bench: raw response window (single burst). */
static void sd_cmd_raw(uint8_t cmd, uint32_t arg, uint8_t *raw, int n) {
    uint8_t tx[8] __attribute__((aligned(4))) = {
        (uint8_t)(0x40 | (cmd & 0x3F)), (uint8_t)(arg >> 24), (uint8_t)(arg >> 16),
        (uint8_t)(arg >> 8), (uint8_t)arg, 0xFF, 0xFF, 0xFF };
    tx[5] = crc7(tx, 5);
    sd_cs(true);
    vTaskDelay(pdMS_TO_TICKS(2));
    sd_txrx(tx, s_rx, 6);
    int want = n > 32 ? 32 : n;
    memset(s_tx, 0xFF, (size_t)want);
    sd_txrx(s_tx, raw, want);
    sd_cs(false);
}

/* Command that is followed by a data block: find R1 without consuming the
 * data token, and leave CS low for the data phase. */
static uint8_t sd_cmd_data(uint8_t cmd, uint32_t arg) {
    uint8_t tx[8] __attribute__((aligned(4))) = {
        (uint8_t)(0x40 | (cmd & 0x3F)), (uint8_t)(arg >> 24), (uint8_t)(arg >> 16),
        (uint8_t)(arg >> 8), (uint8_t)arg, 0xFF, 0xFF, 0xFF };
    tx[5] = crc7(tx, 5);
    sd_cs(true);
    /* Short busy-wait instead of a tick delay: a block read is ~0.5 ms of
     * traffic and a 2 ms sleep would dominate a 256-slot scan. */
    int64_t t0 = esp_timer_get_time();
    while (esp_timer_get_time() - t0 < 200) { }
    if (!sd_txrx(tx, s_rx, 6)) { sd_cs(false); return 0xFF; }
    uint8_t r = 0xFF;
    for (int i = 0; i < 64; i++) {
        r = sd_byte(0xFF);
        if (!(r & 0x80)) return r;      /* CS stays low */
    }
    sd_cs(false);
    return 0xFF;
}

/* Read a data block (len bytes) that follows a command; CS stays low. */
static bool sd_read_data(uint8_t *out, int len) {
    int64_t t0 = esp_timer_get_time();
    uint8_t tok = 0xFF;
    while (esp_timer_get_time() - t0 < 500000) {
        tok = sd_byte(0xFF);
        if (tok == SD_TOKEN_READ) break;
        if (tok != 0xFF) return false;
    }
    if (tok != SD_TOKEN_READ) return false;
    memset(s_tx, 0xFF, (size_t)len + 2);          /* payload + CRC16 */
    if (!sd_txrx(s_tx, s_rx, len + 2)) return false;
    memcpy(out, s_rx, (size_t)len);
    return true;
}

/* The chip sleeps after 5 ms without a command; a frame sent into a sleeping
 * card comes back as garbage, so wake it and try once more. */
static void sd_wake(void) {
    sd_cs(false);
    memset(s_tx, 0xFF, 8);
    sd_txrx(s_tx, s_rx, 8);
    vTaskDelay(pdMS_TO_TICKS(1));
}

static bool sd_read_block(uint32_t block, uint8_t *out) {
    uint32_t addr = s_hc ? block : block * SD_BLOCK;
    uint8_t r = sd_cmd_data(17, addr);
    if (r != 0x00) {
        sd_cs(false);
        sd_wake();
        r = sd_cmd_data(17, addr);
    }
    bool ok = (r == 0x00) && sd_read_data(out, SD_BLOCK);
    sd_cs(false);
    return ok;
}

static bool sd_write_block(uint32_t block, const uint8_t *data) {
    uint32_t addr = s_hc ? block : block * SD_BLOCK;
    uint8_t r = sd_cmd_data(24, addr);
    if (r != 0x00) {
        sd_cs(false);
        sd_wake();
        r = sd_cmd_data(24, addr);
    }
    if (r != 0x00) { sd_cs(false); return false; }
    memcpy(s_tx + 1, data, SD_BLOCK);
    s_tx[0] = SD_TOKEN_WRITE;
    s_tx[SD_BLOCK + 1] = 0xFF;            /* CRC is ignored in SPI mode */
    s_tx[SD_BLOCK + 2] = 0xFF;
    if (!sd_txrx(s_tx, s_rx, SD_BLOCK + 3)) { sd_cs(false); return false; }
    uint8_t resp = sd_byte(0xFF);
    if ((resp & 0x1F) != SD_RESP_ACCEPT) { sd_cs(false); return false; }
    int64_t t0 = esp_timer_get_time();
    while (sd_byte(0xFF) == 0x00) {      /* busy: DO held low */
        if (esp_timer_get_time() - t0 > 1500000) { sd_cs(false); return false; }
    }
    sd_cs(false);
    sd_byte(0xFF);
    return true;
}

/* Number of 512-byte sectors the card declares. */
static uint32_t csd_blocks(const uint8_t *csd) {
    if ((csd[0] >> 6) == 1) {            /* CSD v2: SDHC / SDXC */
        uint32_t c_size = ((uint32_t)(csd[7] & 0x3F) << 16) |
                          ((uint32_t)csd[8] << 8) | csd[9];
        return (c_size + 1u) * 1024u;    /* (C_SIZE+1) * 512 KiB */
    }
    /* CSD v1 (SDSC): capacity in bytes is
     *   (C_SIZE+1) * 2^(C_SIZE_MULT+2) * 2^READ_BL_LEN
     * READ_BL_LEN is 9 (512 B) on most cards, but this NAND reports 10
     * (1024 B) - ignoring it under-reports the card by exactly 2x (120 MiB
     * instead of the real 240 MiB). SPI mode still transfers 512-byte
     * blocks at byte addresses, so the result is converted to 512 B sectors. */
    uint32_t blen   = csd[5] & 0x0F;     /* READ_BL_LEN */
    uint32_t c_size = ((uint32_t)(csd[6] & 0x03) << 10) |
                      ((uint32_t)csd[7] << 2) | (csd[8] >> 6);
    uint32_t c_mult = ((uint32_t)(csd[9] & 0x03) << 1) | (csd[10] >> 7);
    uint64_t bytes  = (uint64_t)(c_size + 1u) << (c_mult + 2u + blen);
    return (uint32_t)(bytes / 512u);
}

void ext_flash_retry(void) {
    s_failed = false;                    /* bench: allow another init attempt */
}

static bool sd_bringup(bool use_cmd8, bool cs_low_always) {
    /* The card needs power-up time plus >= 74 clocks with CS high before it
     * answers CMD0 (SD 2.0 physical layer, 4.2.1). */
    vTaskDelay(pdMS_TO_TICKS(100));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);          /* >= 74 dummy clocks; DAT3 stays low */

    /* Sanity: the CRC7 helper must reproduce the well-known CMD0/CMD8 bytes. */
    {
        uint8_t t0[5] = { 0x40, 0, 0, 0, 0 };
        uint8_t t8[5] = { 0x48, 0, 0, 1, 0xAA };
        ESP_LOGI(TAG, "crc7 self-test: CMD0=%02X (want 95) CMD8=%02X (want 87)",
                 crc7(t0, 5), crc7(t8, 5));
    }

    /* A card left mid-transfer by an earlier session keeps driving DO: clock
     * it out with CS low, then give it the >= 74 dummy clocks with CS high. */
    sd_cs(true);
    memset(s_tx, 0xFF, 32);
    sd_txrx(s_tx, s_rx, 32);
    if (!cs_low_always) sd_cs(false);
    vTaskDelay(pdMS_TO_TICKS(10));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);

    uint8_t r = 0xFF;
    int64_t t_c0 = esp_timer_get_time();
    int attempt = 0;
    while (r != 0x01 && esp_timer_get_time() - t_c0 < 2000000) {
        /* Same shape as ext_flash_dbg_probe(): CS low, settle, command, then
         * read the raw response so a failure shows what the card said. */
        uint8_t tx[8] __attribute__((aligned(4))) = { 0x40, 0, 0, 0, 0, 0x95, 0xFF, 0xFF };
        sd_cs(true);
        vTaskDelay(pdMS_TO_TICKS(2));
        sd_txrx(tx, s_rx, 6);
        uint8_t raw[8];
        for (int i = 0; i < 8; i++) raw[i] = sd_byte(0xFF);
        sd_cs(false);
        r = 0xFF;
        for (int i = 0; i < 8; i++) if (!(raw[i] & 0x80)) { r = raw[i]; break; }
        if (attempt++ < 3)
            ESP_LOGI(TAG, "CMD0 try %d raw: %02X %02X %02X %02X %02X %02X %02X %02X -> r=%02X",
                     attempt, raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6], raw[7], r);
        if (r != 0x01) {
            memset(s_tx, 0xFF, 16);
            sd_txrx(s_tx, s_rx, 16);      /* resync the card */
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    if (r != 0x01) {
        ESP_LOGE(TAG, "CMD0 failed r=%02x (wiring / CS / power?)", r);
        s_failed = true;
        return false;
    }

    vTaskDelay(pdMS_TO_TICKS(20));
    bool v2 = false;
    if (use_cmd8) {
        uint8_t r7[4] = {0};
        r = sd_cmd_ex(8, 0x000001AAu, r7, 4);
        v2 = (r == 0x01 && r7[3] == 0xAA);   /* R7 echoes 0xAA in the last byte */
        ESP_LOGI(TAG, "CMD8 r=%02X r7=%02X %02X %02X %02X -> v2=%d", r,
                 r7[0], r7[1], r7[2], r7[3], (int)v2);
        if (!v2) {
            /* No CMD8 answer: pre-2.0 card. Clock it back to a known state. */
            sd_cs(true);
            memset(s_tx, 0xFF, 16);
            sd_txrx(s_tx, s_rx, 16);
            sd_cs(false);
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    vTaskDelay(pdMS_TO_TICKS(20));
    int64_t t0 = esp_timer_get_time();
    int tries = 0;
    do {
        uint8_t r55 = sd_cmd(55, 0);
        vTaskDelay(pdMS_TO_TICKS(20));
        /* Datasheet step 4: reissue ACMD41 with the operating-voltage window
         * stored (2.7-3.6 V) plus HCS. */
        uint8_t r41 = sd_cmd(41, 0x40FF8000u);
        r = r41;
        if (tries++ < 4)
            ESP_LOGI(TAG, "ACMD41 try %d: CMD55=%02X CMD41=%02X", tries, r55, r41);
        if (esp_timer_get_time() - t0 > 2500000) {
            ESP_LOGW(TAG, "ACMD41 gave up after %d tries (last r=%02X)", tries, r);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    } while (r != 0x00);
    ESP_LOGI(TAG, "ACMD41 ready after %d tries", tries);

    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t ocr[4] = {0};
    r = sd_cmd_ex(58, 0, ocr, 4);
    ESP_LOGI(TAG, "CMD58 r=%02X OCR=%02X %02X %02X %02X", r, ocr[0], ocr[1], ocr[2], ocr[3]);
    if (r != 0x00) { ESP_LOGE(TAG, "CMD58 failed r=%02x", r); s_failed = true; return false; }
    s_hc = (ocr[0] & 0x40) != 0;          /* CCS: block addressing */

    if (!s_hc) {
        r = sd_cmd(16, SD_BLOCK);
        sd_cs(false);
        if (r != 0x00) { ESP_LOGE(TAG, "CMD16 failed r=%02x", r); s_failed = true; return false; }
    }

    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t csd[16] = {0};
    r = sd_cmd_data(9, 0);
    bool csd_ok = (r == 0x00) && sd_read_data(csd, 16);
    sd_cs(false);
    if (!csd_ok) { ESP_LOGE(TAG, "CMD9 (CSD) failed"); s_failed = true; return false; }
    s_blocks = csd_blocks(csd);

    return true;
}

bool ext_flash_init(void) {
    if (s_init) return true;
    if (s_failed) return false;          /* one attempt per boot is enough */

    if (!s_cs_early_low) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << EXT_FLASH_CS,
            .mode = GPIO_MODE_OUTPUT,
        };
        gpio_config(&io);
        gpio_set_level(EXT_FLASH_CS, 1);
    }

    if (!s_scratch_ready) {
        s_tx = (uint8_t *)heap_caps_aligned_alloc(32, SD_BLOCK + 16,
                                                  MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        s_rx = (uint8_t *)heap_caps_aligned_alloc(32, SD_BLOCK + 16,
                                                  MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        s_wb = (uint8_t *)heap_caps_aligned_alloc(32, SD_BLOCK,
                                                  MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        s_blk = (uint8_t *)heap_caps_aligned_alloc(32, SD_BLOCK,
                                                   MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!s_tx || !s_rx || !s_wb || !s_blk) {
            ESP_LOGE(TAG, "scratch alloc failed");
            s_failed = true;
            return false;
        }
        s_scratch_ready = true;
    }

    spi_bus_config_t bus = {
        .mosi_io_num = EXT_FLASH_MOSI,
        .miso_io_num = EXT_FLASH_MISO,
        .sclk_io_num = EXT_FLASH_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SD_BLOCK + 16,
    };
    if (!s_bus_ready) {
        esp_err_t e = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
        if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "bus init failed: %s", esp_err_to_name(e));
            return false;
        }
        s_bus_ready = true;
    }

    spi_device_interface_config_t d = {
        .clock_speed_hz = SD_INIT_HZ,
        .mode = 0,
        .spics_io_num = -1,               /* CS is driven by hand: SD needs it */
        .queue_size = 1,
    };
    if (!s_dev_ready) {
        esp_err_t e = spi_bus_add_device(SPI3_HOST, &d, &s_dev);
        if (e != ESP_OK) { ESP_LOGE(TAG, "add device failed: %s", esp_err_to_name(e)); return false; }
        s_dev_ready = true;
        s_lock = xSemaphoreCreateMutex();
    }

    /* The card keeps whatever state an earlier session left it in, and a plain
     * CMD0 is not always enough to clear it: retry the whole bring-up, with
     * and without CMD8, before giving up. */
    /* Try the documented order first (dummy clocks with CS high, then DAT3 low
     * + CMD0), then DAT3 held low throughout - the card latches its mode at
     * power-up, so both framings are worth a shot. */
    bool up = false;
    for (int v = 0; v < 4 && !up; v++) {
        bool cmd8 = (v & 1) == 0;
        bool low = v >= 2;
        ESP_LOGI(TAG, "bring-up variant %d (cmd8=%d cs_low=%d)", v, (int)cmd8, (int)low);
        up = sd_bringup(cmd8, low);
    }
    if (!up) { s_failed = true; return false; }

    /* switch to the run clock now that the card is initialised */
    spi_bus_remove_device(s_dev);
    d.clock_speed_hz = EXT_FLASH_HZ;
    esp_err_t e2 = spi_bus_add_device(SPI3_HOST, &d, &s_dev);
    if (e2 != ESP_OK) {
        ESP_LOGE(TAG, "re-add device failed: %s", esp_err_to_name(e2));
        s_failed = true;
        return false;
    }

    s_init = true;
    ESP_LOGI(TAG, "SD NAND ready: %s, %u blocks = %u MB, %d kHz",
             s_hc ? "SDHC" : "SDSC", (unsigned)s_blocks,
             (unsigned)(s_blocks / 2048u), EXT_FLASH_HZ / 1000);
    return true;
}

static bool wb_flush(void) {
    if (!s_wb_valid || !s_wb_dirty) return true;
    if (!sd_write_block(s_wb_block, s_wb)) return false;
    s_wb_dirty = false;
    return true;
}

bool ext_flash_flush(void) {
    if (!s_init) return false;
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = wb_flush();
    if (s_lock) xSemaphoreGive(s_lock);
    return ok;
}

bool ext_flash_erase_sector(uint32_t addr) {
    if (!s_init) return false;
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t block = addr / SD_BLOCK;
    if (s_wb_valid && s_wb_block == block) { s_wb_valid = false; s_wb_dirty = false; }
    memset(s_blk, 0xFF, SD_BLOCK);
    bool ok = sd_write_block(block, s_blk);
    if (s_lock) xSemaphoreGive(s_lock);
    return ok;
}

bool ext_flash_read(uint32_t addr, void *buf, int n) {
    if (!s_init || n <= 0) return false;
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    uint8_t *dst = (uint8_t *)buf;
    bool ok = true;
    while (n > 0 && ok) {
        uint32_t block = addr / SD_BLOCK;
        int off = (int)(addr % SD_BLOCK);
        int chunk = (n < SD_BLOCK - off) ? n : (SD_BLOCK - off);
        if (s_wb_valid && s_wb_block == block) {
            memcpy(dst, s_wb + off, (size_t)chunk);
        } else {
            if (!sd_read_block(block, s_blk)) { ok = false; break; }
            memcpy(dst, s_blk + off, (size_t)chunk);
        }
        addr += (uint32_t)chunk;
        dst += chunk;
        n -= chunk;
    }
    if (s_lock) xSemaphoreGive(s_lock);
    return ok;
}

bool ext_flash_write(uint32_t addr, const void *buf, int n) {
    if (!s_init || n <= 0) return false;
    int total = n;
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    const uint8_t *src = (const uint8_t *)buf;
    bool ok = true;
    while (n > 0 && ok) {
        uint32_t block = addr / SD_BLOCK;
        int off = (int)(addr % SD_BLOCK);
        int chunk = (n < SD_BLOCK - off) ? n : (SD_BLOCK - off);
        if (off == 0 && chunk == SD_BLOCK) {
            if (s_wb_valid && s_wb_block == block) { s_wb_valid = false; s_wb_dirty = false; }
            ok = sd_write_block(block, src);
        } else {
            if (!s_wb_valid || s_wb_block != block) {
                if (!wb_flush()) { ok = false; break; }
                if (!sd_read_block(block, s_wb)) { ok = false; break; }
                s_wb_block = block;
                s_wb_valid = true;
                s_wb_dirty = false;
            }
            memcpy(s_wb + off, src, (size_t)chunk);
            s_wb_dirty = true;
        }
        addr += (uint32_t)chunk;
        src += chunk;
        n -= chunk;
    }
    /* Record-sized writes must land immediately; only the small streaming
     * sample writes (20-byte race samples) stay in the cache until the next
     * block change or ext_flash_flush(). */
    if (ok && total >= 64) ok = wb_flush();
    if (s_lock) xSemaphoreGive(s_lock);
    return ok;
}

uint32_t ext_flash_size(void) { return s_blocks * SD_BLOCK; }

bool ext_flash_read_jedec(uint8_t id[3]) {
    if (!s_init) { id[0] = id[1] = id[2] = 0; return false; }
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    uint8_t cid[16] = {0};
    uint8_t r = sd_cmd_data(10, 0);
    bool ok = (r == 0x00) && sd_read_data(cid, 16);
    sd_cs(false);
    if (ok) { id[0] = cid[0]; id[1] = cid[1]; id[2] = cid[2]; }
    if (s_lock) xSemaphoreGive(s_lock);
    return ok;
}

bool ext_flash_probe(uint8_t id[3]) {
    if (!ext_flash_init()) return false;
    return ext_flash_read_jedec(id);
}

/* Bench: dump the raw CSD/CID/OCR registers and probe the address boundary.
 * This is the evidence for the card's real capacity: the CSD is what the card
 * itself declares, and a read past the last declared block must fail. */
static void dbg_hex(const char *tag, const uint8_t *b, int n) {
    char line[3 * 16 + 1];
    for (int i = 0; i < n; i += 16) {
        int p = 0;
        for (int k = i; k < i + 16 && k < n; k++) p += sprintf(line + p, "%02X ", b[k]);
        ESP_LOGI(TAG, "%s[%02d] %s", tag, i, line);
    }
}

/* Bench: raw block read/write latency and throughput. Writes go to 16 MB,
 * past the store layout, so no user data is touched. */
void ext_flash_dbg_bench(void) {
    if (!s_init) { ESP_LOGE(TAG, "not initialised"); return; }
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    const uint32_t base = 0x01000000u / 512u;      /* sector index of 16 MB */
    static uint8_t buf[512];
    for (int i = 0; i < 512; i++) buf[i] = (uint8_t)(i * 7 + 0x5A);

    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < 32; i++) sd_write_block(base + i, buf);
    int64_t t1 = esp_timer_get_time();
    ESP_LOGI(TAG, "BENCH write: %lld us/block, %.1f KB/s",
             (long long)((t1 - t0) / 32), 512.0 * 32 / ((t1 - t0) / 1000.0));

    t0 = esp_timer_get_time();
    for (int i = 0; i < 32; i++) sd_read_block(base + i, buf);
    t1 = esp_timer_get_time();
    ESP_LOGI(TAG, "BENCH read : %lld us/block, %.1f KB/s",
             (long long)((t1 - t0) / 32), 512.0 * 32 / ((t1 - t0) / 1000.0));

    /* verify the 32 blocks just written */
    int bad = 0;
    for (int i = 0; i < 32; i++) {
        if (!sd_read_block(base + i, buf)) { bad++; continue; }
        for (int k = 0; k < 512; k++)
            if (buf[k] != (uint8_t)(k * 7 + 0x5A)) { bad++; break; }
    }
    ESP_LOGI(TAG, "BENCH verify: %d/32 blocks mismatched", bad);
    if (s_lock) xSemaphoreGive(s_lock);
}

void ext_flash_dbg_info(void) {
    if (!s_init) { ESP_LOGE(TAG, "not initialised"); return; }
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);

    uint8_t csd[16] = {0}, cid[16] = {0}, ocr[4] = {0};
    uint8_t r9  = sd_cmd_data(9, 0);
    bool csd_ok = (r9 == 0x00) && sd_read_data(csd, 16);
    sd_cs(false);
    uint8_t r10 = sd_cmd_data(10, 0);
    bool cid_ok = (r10 == 0x00) && sd_read_data(cid, 16);
    sd_cs(false);
    uint8_t r58 = sd_cmd_ex(58, 0, ocr, 4);
    sd_cs(false);

    ESP_LOGI(TAG, "---- SD registers (CMD9 r1=%02X ok=%d, CMD10 r1=%02X ok=%d, CMD58 r1=%02X) ----",
             r9, csd_ok, r10, cid_ok, r58);
    if (csd_ok) {
        dbg_hex("CSD", csd, 16);
        int structure = csd[0] >> 6;
        int blen = csd[5] & 0x0F;
        ESP_LOGI(TAG, "CSD_STRUCTURE=%d (0=v1.0/SDSC, 1=v2.0/SDHC)  READ_BL_LEN=%d (2^%d=%d bytes)",
                 structure, blen, blen, 1 << blen);
        if (structure == 0) {
            uint32_t c_size = ((uint32_t)(csd[6] & 0x03) << 10) |
                              ((uint32_t)csd[7] << 2) | (csd[8] >> 6);
            uint32_t c_mult = ((uint32_t)(csd[9] & 0x03) << 1) | (csd[10] >> 7);
            uint64_t bytes = (uint64_t)(c_size + 1u) << (c_mult + 2u + blen);
            ESP_LOGI(TAG, "SDSC: C_SIZE=%u C_SIZE_MULT=%u READ_BL_LEN=%u -> "
                          "(C_SIZE+1)<<(C_SIZE_MULT+2+READ_BL_LEN) = %llu bytes = %llu MiB = %llu MB",
                     c_size, c_mult, blen, (unsigned long long)bytes,
                     (unsigned long long)(bytes / 1048576ull),
                     (unsigned long long)(bytes / 1000000ull));
        } else {
            uint32_t c_size = ((uint32_t)(csd[7] & 0x3F) << 16) |
                              ((uint32_t)csd[8] << 8) | csd[9];
            ESP_LOGI(TAG, "SDHC: C_SIZE=%u -> (C_SIZE+1)*1024 = %u blocks",
                     c_size, (c_size + 1u) * 1024u);
        }
    }
    if (cid_ok) {
        dbg_hex("CID", cid, 16);
        uint32_t psn = ((uint32_t)cid[9] << 24) | ((uint32_t)cid[10] << 16) |
                       ((uint32_t)cid[11] << 8) | cid[12];
        uint32_t mdt = (((uint32_t)(cid[13] & 0x0F)) << 8) | cid[14];
        ESP_LOGI(TAG, "CID: MID=%02X OID=%02X%02X PNM='%c%c%c%c%c' PRV=%02X PSN=%08X MDT=%u-%02u",
                 cid[0], cid[1], cid[2],
                 (cid[3] >= 32 && cid[3] < 127) ? cid[3] : '.',
                 (cid[4] >= 32 && cid[4] < 127) ? cid[4] : '.',
                 (cid[5] >= 32 && cid[5] < 127) ? cid[5] : '.',
                 (cid[6] >= 32 && cid[6] < 127) ? cid[6] : '.',
                 (cid[7] >= 32 && cid[7] < 127) ? cid[7] : '.',
                 cid[8], psn, 2000 + (mdt >> 4), mdt & 0x0F);
    }
    uint32_t ocr32 = ((uint32_t)ocr[0] << 24) | ((uint32_t)ocr[1] << 16) |
                     ((uint32_t)ocr[2] << 8) | ocr[3];
    ESP_LOGI(TAG, "OCR=%08X  powerup=%d CCS=%d (%s)",
             ocr32, (ocr32 >> 31) & 1, (ocr32 >> 30) & 1,
             ((ocr32 >> 30) & 1) ? "SDHC/SDXC block addressed" : "SDSC byte addressed");

    uint64_t bytes = (uint64_t)s_blocks * 512u;
    ESP_LOGI(TAG, "driver capacity: %u blocks x 512 = %llu bytes = %llu MiB = %llu MB (decimal)",
             (unsigned)s_blocks, (unsigned long long)bytes,
             (unsigned long long)(bytes / 1048576ull),
             (unsigned long long)(bytes / 1000000ull));

    /* Address boundary: the last declared block must read, one past it must
     * not. A far block is compared with block 0 to catch a wrap-around. */
    uint8_t *b0 = (uint8_t *)malloc(512), *b1 = (uint8_t *)malloc(512);
    uint8_t *b2 = (uint8_t *)malloc(512), *b3 = (uint8_t *)malloc(512);
    uint8_t *b4 = (uint8_t *)malloc(512);
    if (b0 && b1 && b2 && b3 && b4) {
        bool ok0    = sd_read_block(0, b0);
        bool oklast = sd_read_block(s_blocks - 1, b1);
        bool oknext = sd_read_block(s_blocks, b2);
        uint32_t far = s_blocks + 65536u;
        bool okfar  = sd_read_block(far, b3);
        bool wrap_next = oknext && ok0 && memcmp(b0, b2, 512) == 0;
        bool wrap_far  = okfar  && ok0 && memcmp(b0, b3, 512) == 0;
        /* Alias probe: a 2 Gb (256 MiB) NAND has 524288 sectors of address
         * space, so a read far past the declared user area should return the
         * data of the block 524288 lower if the card aliases there. */
        uint32_t alias = far - 524288u;
        bool okalias = sd_read_block(alias, b4);
        bool aliased = okfar && okalias && memcmp(b3, b4, 512) == 0;
        ESP_LOGI(TAG, "alias: far(%u) vs far-524288(%u) -> %s%s",
                 (unsigned)far, (unsigned)alias, okalias ? "OK" : "FAIL",
                 aliased ? " == identical (address space wraps at 256 MiB)" : " (different)");
        ESP_LOGI(TAG, "boundary: block 0=%s, last(%u)=%s, %u=%s%s, far(%u)=%s%s",
                 ok0 ? "OK" : "FAIL", (unsigned)(s_blocks - 1), oklast ? "OK" : "FAIL",
                 (unsigned)s_blocks, oknext ? "OK" : "FAIL",
                 wrap_next ? " ==block0 (WRAPS at capacity)" : "",
                 (unsigned)far, okfar ? "OK" : "FAIL",
                 wrap_far ? " ==block0 (WRAPS at capacity)" : "");
    }
    free(b0); free(b1); free(b2); free(b3); free(b4);
    if (s_lock) xSemaphoreGive(s_lock);
}

void ext_flash_dbg_probe(void) {
    ESP_LOGI(TAG, "pins cs=%d miso=%d sck=%d mosi=%d", EXT_FLASH_CS, EXT_FLASH_MISO,
             EXT_FLASH_SCLK, EXT_FLASH_MOSI);
    if (!s_dev_ready) { ESP_LOGE(TAG, "no spi device"); return; }
    gpio_set_level(EXT_FLASH_CS, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_LOGI(TAG, "miso idle (cs high) = %d", gpio_get_level(EXT_FLASH_MISO));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, NULL, 16);
    sd_cs(true);
    vTaskDelay(pdMS_TO_TICKS(2));
    ESP_LOGI(TAG, "miso (cs low) = %d", gpio_get_level(EXT_FLASH_MISO));
    uint8_t tx[6] = { 0x40, 0, 0, 0, 0, 0x95 };
    sd_txrx(tx, NULL, 6);
    uint8_t r[8];
    for (int i = 0; i < 8; i++) r[i] = sd_byte(0xFF);
    sd_cs(false);
    ESP_LOGI(TAG, "CMD0 raw resp: %02X %02X %02X %02X %02X %02X %02X %02X",
             r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
}

/* Bench: CMD55 answered with "illegal command + CRC error", so try the framing
 * variants (dummy bytes after CS low, settle delay) and report which one the
 * card decodes cleanly. */
void ext_flash_dbg_variants(void) {
    if (!s_dev_ready) { ESP_LOGE(TAG, "no spi device"); return; }
    uint8_t raw[8];

    /* A: CMD55 right after a CMD0 that the card answered. Try dummy clocks
     * after CS low and a settle delay; log the raw response each time. */
    for (int dummy = 0; dummy <= 4; dummy++) {
        for (int settle = 0; settle <= 2; settle += 2) {
            sd_cs(true);
            memset(s_tx, 0xFF, 32);
            sd_txrx(s_tx, s_rx, 32);
            sd_cs(false);
            vTaskDelay(pdMS_TO_TICKS(10));
            memset(s_tx, 0xFF, 16);
            sd_txrx(s_tx, s_rx, 16);

            sd_cmd_raw(0, 0, raw, 8);
            uint8_t r0 = 0xFF;
            for (int k = 0; k < 8; k++) if (!(raw[k] & 0x80)) { r0 = raw[k]; break; }
            vTaskDelay(pdMS_TO_TICKS(20));

            uint8_t tx[16] __attribute__((aligned(4)));
            memset(tx, 0xFF, sizeof(tx));
            tx[dummy + 0] = 0x77;
            tx[dummy + 1] = 0; tx[dummy + 2] = 0; tx[dummy + 3] = 0; tx[dummy + 4] = 0;
            tx[dummy + 5] = crc7(&tx[dummy], 5);
            sd_cs(true);
            if (settle) vTaskDelay(pdMS_TO_TICKS(settle));
            sd_txrx(tx, s_rx, dummy + 6);
            for (int k = 0; k < 8; k++) raw[k] = sd_byte(0xFF);
            sd_cs(false);
            uint8_t r55 = 0xFF;
            for (int k = 0; k < 8; k++) if (!(raw[k] & 0x80)) { r55 = raw[k]; break; }
            ESP_LOGI(TAG, "A dummy=%d settle=%d: CMD0=%02X CMD55=%02X raw[%02X %02X %02X %02X]",
                     dummy, settle, r0, r55, raw[0], raw[1], raw[2], raw[3]);
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    sd_cs(true);
    memset(s_tx, 0xFF, 32);
    sd_txrx(s_tx, s_rx, 32);
    sd_cs(false);
    vTaskDelay(pdMS_TO_TICKS(10));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);
    sd_cmd_raw(0, 0, raw, 8);
    ESP_LOGI(TAG, "variant setup CMD0: %02X %02X %02X %02X", raw[0], raw[1], raw[2], raw[3]);

    for (int dummy = 0; dummy <= 4; dummy++) {
        for (int settle = 0; settle <= 2; settle += 2) {
            uint8_t tx[16] __attribute__((aligned(4)));
            memset(tx, 0xFF, sizeof(tx));
            tx[dummy + 0] = 0x77;             /* CMD55, arg 0 */
            tx[dummy + 1] = 0; tx[dummy + 2] = 0; tx[dummy + 3] = 0; tx[dummy + 4] = 0;
            tx[dummy + 5] = crc7(&tx[dummy], 5);
            sd_cs(true);
            if (settle) vTaskDelay(pdMS_TO_TICKS(settle));
            sd_txrx(tx, s_rx, dummy + 6);
            for (int i = 0; i < 8; i++) raw[i] = sd_byte(0xFF);
            sd_cs(false);
            ESP_LOGI(TAG, "CMD55 dummy=%d settle=%dms -> %02X %02X %02X %02X %02X %02X",
                     dummy, settle, raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}

/* Bench: MOSI/MISO swapped on the board? Rebuild the bus with the two data
 * lines exchanged and re-probe CMD0 + CMD55. */
void ext_flash_dbg_swap(void) {
    if (s_dev_ready) { spi_bus_remove_device(s_dev); s_dev_ready = false; }
    if (s_bus_ready) { spi_bus_free(SPI3_HOST); s_bus_ready = false; }
    s_init = false;
    s_failed = false;

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << EXT_FLASH_CS,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(EXT_FLASH_CS, 1);

    spi_bus_config_t bus = {
        .mosi_io_num = EXT_FLASH_MISO,     /* swapped */
        .miso_io_num = EXT_FLASH_MOSI,
        .sclk_io_num = EXT_FLASH_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SD_BLOCK + 16,
    };
    esp_err_t e = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "swap bus init failed: %s", esp_err_to_name(e));
        return;
    }
    s_bus_ready = true;
    spi_device_interface_config_t d = {
        .clock_speed_hz = SD_INIT_HZ,
        .mode = 0,
        .spics_io_num = -1,
        .queue_size = 1,
    };
    if (spi_bus_add_device(SPI3_HOST, &d, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "swap add device failed");
        return;
    }
    s_dev_ready = true;

    uint8_t raw[8];
    sd_cs(true);
    memset(s_tx, 0xFF, 32);
    sd_txrx(s_tx, s_rx, 32);
    sd_cs(false);
    vTaskDelay(pdMS_TO_TICKS(10));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);

    sd_cmd_raw(0, 0, raw, 8);
    ESP_LOGI(TAG, "SWAP CMD0  raw: %02X %02X %02X %02X %02X %02X",
             raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
    vTaskDelay(pdMS_TO_TICKS(20));
    sd_cmd_raw(55, 0, raw, 8);
    ESP_LOGI(TAG, "SWAP CMD55 raw: %02X %02X %02X %02X %02X %02X",
             raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
    vTaskDelay(pdMS_TO_TICKS(20));
    sd_cmd_raw(41, 0, raw, 8);
    ESP_LOGI(TAG, "SWAP CMD41 raw: %02X %02X %02X %02X %02X %02X",
             raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
}

/* Bench: ACMD41 argument variants. The datasheet wants ACMD41 reissued with
 * the operating-voltage window stored, so try arg 0 / HCS / window / both. */
void ext_flash_dbg_acmd41(void) {
    if (!s_dev_ready) { ESP_LOGE(TAG, "no spi device"); return; }
    uint8_t raw[8];
    static const uint32_t args[] = { 0x00000000u, 0x40000000u, 0x00FF8000u, 0x40FF8000u };

    sd_cs(true);
    memset(s_tx, 0xFF, 32);
    sd_txrx(s_tx, s_rx, 32);
    sd_cs(false);
    vTaskDelay(pdMS_TO_TICKS(10));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);
    sd_cmd_raw(0, 0, raw, 8);
    ESP_LOGI(TAG, "A41 setup CMD0: %02X %02X %02X %02X", raw[0], raw[1], raw[2], raw[3]);
    vTaskDelay(pdMS_TO_TICKS(20));

    for (unsigned i = 0; i < sizeof(args) / sizeof(args[0]); i++) {
        sd_cmd_raw(55, 0, raw, 8);
        uint8_t r55 = 0xFF;
        for (int k = 0; k < 8; k++) if (!(raw[k] & 0x80)) { r55 = raw[k]; break; }
        vTaskDelay(pdMS_TO_TICKS(5));
        sd_cmd_raw(41, args[i], raw, 8);
        ESP_LOGI(TAG, "A41 arg=%08lX: CMD55=%02X CMD41 raw %02X %02X %02X %02X %02X %02X",
                 (unsigned long)args[i], r55, raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/* Bench: try the alternative bring-up paths. CMD55 answered "illegal command",
 * so also try the MMC-style CMD1 (SEND_OP_COND) and plain ACMD41. */
void ext_flash_dbg_paths(void) {
    if (!s_dev_ready) { ESP_LOGE(TAG, "no spi device"); return; }
    uint8_t raw[8];

    for (int path = 0; path < 3; path++) {
        sd_cs(true);
        memset(s_tx, 0xFF, 32);
        sd_txrx(s_tx, s_rx, 32);
        sd_cs(false);
        vTaskDelay(pdMS_TO_TICKS(10));
        memset(s_tx, 0xFF, 16);
        sd_txrx(s_tx, s_rx, 16);
        sd_cmd_raw(0, 0, raw, 8);
        uint8_t r0 = 0xFF;
        for (int k = 0; k < 8; k++) if (!(raw[k] & 0x80)) { r0 = raw[k]; break; }
        vTaskDelay(pdMS_TO_TICKS(20));

        uint8_t r1 = 0xFF;
        for (int i = 0; i < 8; i++) {
            if (path == 0) {
                sd_cmd_raw(1, 0x40FF8000u, raw, 8);            /* CMD1 SEND_OP_COND */
            } else {
                sd_cmd_raw(55, 0, raw, 8);
                vTaskDelay(pdMS_TO_TICKS(5));
                sd_cmd_raw(41, path == 1 ? 0x40FF8000u : 0u, raw, 8);
            }
            r1 = 0xFF;
            for (int k = 0; k < 8; k++) if (!(raw[k] & 0x80)) { r1 = raw[k]; break; }
            if (r1 == 0x00) break;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        ESP_LOGI(TAG, "PATH %d (%s): CMD0=%02X ready=%02X after %d tries",
                 path, path == 0 ? "CMD1" : (path == 1 ? "ACMD41+win" : "ACMD41 arg0"),
                 r0, r1, 8);
        if (r1 == 0x00) {
            sd_cmd_raw(58, 0, raw, 8);
            ESP_LOGI(TAG, "PATH %d CMD58 raw: %02X %02X %02X %02X %02X %02X", path,
                     raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
        }
    }
}

/* Bench: the byte right after the command keeps looking like my own command
 * byte (0x69 -> 0xE0, 0x77 -> 0xF0). Dump what comes back *during* the command
 * phase to see whether DAT0 is echoing MOSI. */
void ext_flash_dbg_echo(void) {
    if (!s_dev_ready) { ESP_LOGE(TAG, "no spi device"); return; }
    uint8_t raw[8];

    sd_cs(true);
    memset(s_tx, 0xFF, 32);
    sd_txrx(s_tx, s_rx, 32);
    sd_cs(false);
    vTaskDelay(pdMS_TO_TICKS(10));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);
    sd_cmd_raw(0, 0, raw, 8);
    ESP_LOGI(TAG, "ECHO setup CMD0: %02X %02X %02X %02X", raw[0], raw[1], raw[2], raw[3]);
    vTaskDelay(pdMS_TO_TICKS(20));

    static const uint8_t cmds[] = { 55, 41, 17 };
    for (unsigned c = 0; c < sizeof(cmds); c++) {
        uint8_t tx[8] __attribute__((aligned(4))) = {
            (uint8_t)(0x40 | cmds[c]), 0, 0, 0, 0, 0xFF, 0xFF, 0xFF };
        tx[5] = crc7(tx, 5);
        sd_cs(true);
        vTaskDelay(pdMS_TO_TICKS(2));
        sd_txrx(tx, s_rx, 6);                    /* s_rx holds the echo */
        uint8_t during[6];
        memcpy(during, s_rx, 6);
        for (int i = 0; i < 8; i++) raw[i] = sd_byte(0xFF);
        sd_cs(false);
        ESP_LOGI(TAG, "ECHO cmd=%02X sent[%02X %02X %02X %02X %02X %02X] "
                 "during[%02X %02X %02X %02X %02X %02X] after[%02X %02X %02X %02X]",
                 tx[0], tx[0], tx[1], tx[2], tx[3], tx[4], tx[5],
                 during[0], during[1], during[2], during[3], during[4], during[5],
                 raw[0], raw[1], raw[2], raw[3]);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/* Bench: maybe the response simply arrives later than the 8 bytes I read.
 * Clock 32 bytes after each command and dump them all. */
void ext_flash_dbg_long(void) {
    if (!s_dev_ready) { ESP_LOGE(TAG, "no spi device"); return; }
    uint8_t raw[32];

    sd_cs(true);
    memset(s_tx, 0xFF, 32);
    sd_txrx(s_tx, s_rx, 32);
    sd_cs(false);
    vTaskDelay(pdMS_TO_TICKS(10));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);

    static const uint8_t cmds[] = { 0, 55, 41, 58 };
    for (unsigned c = 0; c < sizeof(cmds); c++) {
        uint8_t tx[8] __attribute__((aligned(4))) = {
            (uint8_t)(0x40 | cmds[c]), 0, 0, 0, 0, 0xFF, 0xFF, 0xFF };
        tx[5] = crc7(tx, 5);
        sd_cs(true);
        vTaskDelay(pdMS_TO_TICKS(2));
        sd_txrx(tx, s_rx, 6);
        memset(s_tx, 0xFF, 32);
        sd_txrx(s_tx, raw, 32);
        sd_cs(false);
        ESP_LOGI(TAG, "LONG cmd=%02X:", tx[0]);
        ESP_LOGI(TAG, "  00-15: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                 raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6], raw[7],
                 raw[8], raw[9], raw[10], raw[11], raw[12], raw[13], raw[14], raw[15]);
        ESP_LOGI(TAG, "  16-31: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                 raw[16], raw[17], raw[18], raw[19], raw[20], raw[21], raw[22], raw[23],
                 raw[24], raw[25], raw[26], raw[27], raw[28], raw[29], raw[30], raw[31]);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/* Bench: the card answers CMD0 but calls CMD55 "illegal + CRC error", which is
 * what a clock-phase mismatch looks like. Re-add the device in each SPI mode
 * and probe CMD0 / CMD55 / CMD41. */
void ext_flash_dbg_spimode(int mode) {
    if (s_dev_ready) { spi_bus_remove_device(s_dev); s_dev_ready = false; }
    spi_device_interface_config_t d = {
        .clock_speed_hz = SD_INIT_HZ,
        .mode = mode,
        .spics_io_num = -1,
        .queue_size = 1,
    };
    if (spi_bus_add_device(SPI3_HOST, &d, &s_dev) != ESP_OK) {
        ESP_LOGE(TAG, "spimode %d: add device failed", mode);
        return;
    }
    s_dev_ready = true;

    uint8_t raw[8];
    sd_cs(true);
    memset(s_tx, 0xFF, 32);
    sd_txrx(s_tx, s_rx, 32);
    sd_cs(false);
    vTaskDelay(pdMS_TO_TICKS(10));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);

    uint8_t r0 = sd_cmd(0, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t r55 = sd_cmd(55, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t r41 = sd_cmd(41, 0x40FF8000u);
    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t r58 = sd_cmd(58, 0);
    ESP_LOGI(TAG, "SPIMODE %d: CMD0=%02X CMD55=%02X CMD41=%02X CMD58=%02X",
             mode, r0, r55, r41, r58);
    (void)raw;
}

/* Bench: can the ESP32 actually drive CS / MOSI / SCK? Drives each pin as a
 * plain GPIO and reads it back (input buffer on). Leaves the SPI pins as
 * outputs, so run this last / re-init afterwards. */
void ext_flash_dbg_pins(void) {
    static const int pins[4] = { EXT_FLASH_CS, EXT_FLASH_MOSI, EXT_FLASH_SCLK, EXT_FLASH_MISO };
    static const char *names[4] = { "CS", "MOSI", "SCK", "MISO" };
    for (int i = 0; i < 4; i++) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << pins[i],
            .mode = GPIO_MODE_INPUT_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
        };
        gpio_config(&io);
        gpio_set_level(pins[i], 1);
        vTaskDelay(pdMS_TO_TICKS(2));
        int hi = gpio_get_level(pins[i]);
        gpio_set_level(pins[i], 0);
        vTaskDelay(pdMS_TO_TICKS(2));
        int lo = gpio_get_level(pins[i]);
        ESP_LOGI(TAG, "PIN %-4s io%d: drove 1 -> read %d, drove 0 -> read %d",
                 names[i], pins[i], hi, lo);
    }
    gpio_set_level(EXT_FLASH_CS, 1);
}

/* Bench: the console probe only works ~20 s after power-up, so retry the
 * bring-up every 2 s and report when the card finally accepts commands. */
void ext_flash_dbg_wait(int seconds) {
    if (!s_dev_ready) { ESP_LOGE(TAG, "no spi device"); return; }
    for (int t = 0; t <= seconds; t += 2) {
        uint8_t r0 = sd_cmd(0, 0);
        vTaskDelay(pdMS_TO_TICKS(1));
        uint8_t r55 = sd_cmd(55, 0);
        vTaskDelay(pdMS_TO_TICKS(1));
        uint8_t r41 = sd_cmd(41, 0x40FF8000u);
        ESP_LOGI(TAG, "WAIT t=%2ds: CMD0=%02X CMD55=%02X CMD41=%02X", t, r0, r55, r41);
        if (r41 == 0x00) {
            ESP_LOGI(TAG, "WAIT: card ready after ~%d s", t);
            s_failed = false;
            if (ext_flash_init()) ESP_LOGI(TAG, "WAIT: full init OK, %u MB",
                                          (unsigned)(ext_flash_size() / (1024u * 1024u)));
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    ESP_LOGE(TAG, "WAIT: still not ready after %d s", seconds);
}

/* Bench: hold CS low for the whole exchange instead of toggling it per
 * command, and see whether the card then decodes CMD0/CMD55/CMD41. */
void ext_flash_dbg_hold(void) {
    if (!s_dev_ready) { ESP_LOGE(TAG, "no spi device"); return; }
    uint8_t raw[8];
    s_cs_hold = false;
    sd_cs(true);
    memset(s_tx, 0xFF, 32);
    sd_txrx(s_tx, s_rx, 32);
    sd_cs(false);
    vTaskDelay(pdMS_TO_TICKS(10));
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);

    s_cs_hold = true;
    sd_cs(true);
    vTaskDelay(pdMS_TO_TICKS(2));
    sd_cmd_raw(0, 0, raw, 8);
    ESP_LOGI(TAG, "HOLD CMD0  raw: %02X %02X %02X %02X %02X %02X",
             raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
    vTaskDelay(pdMS_TO_TICKS(20));
    sd_cmd_raw(55, 0, raw, 8);
    ESP_LOGI(TAG, "HOLD CMD55 raw: %02X %02X %02X %02X %02X %02X",
             raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
    vTaskDelay(pdMS_TO_TICKS(20));
    sd_cmd_raw(41, 0, raw, 8);
    ESP_LOGI(TAG, "HOLD CMD41 raw: %02X %02X %02X %02X %02X %02X",
             raw[0], raw[1], raw[2], raw[3], raw[4], raw[5]);
    s_cs_hold = false;
    sd_cs(false);
}

/* Bench: identify a raw SPI NAND (the SD protocol would answer CMD0, a raw
 * NAND answers 0x9F / 0x90 with an ID). */
void ext_flash_dbg_nand(void) {
    if (!s_dev_ready) { ESP_LOGE(TAG, "no spi device"); return; }
    gpio_set_level(EXT_FLASH_CS, 1);
    memset(s_tx, 0xFF, 16);
    sd_txrx(s_tx, s_rx, 16);

    sd_cs(true);
    memset(s_tx, 0, 16);
    s_tx[0] = 0x9F;
    sd_txrx(s_tx, s_rx, 16);
    sd_cs(false);
    ESP_LOGI(TAG, "0x9F read-ID  -> %02X %02X %02X %02X %02X %02X",
             s_rx[1], s_rx[2], s_rx[3], s_rx[4], s_rx[5], s_rx[6]);

    sd_cs(true);
    memset(s_tx, 0, 16);
    s_tx[0] = 0x90;
    sd_txrx(s_tx, s_rx, 16);
    sd_cs(false);
    ESP_LOGI(TAG, "0x90 legacy-ID -> %02X %02X %02X %02X",
             s_rx[4], s_rx[5], s_rx[6], s_rx[7]);

    sd_cs(true);
    memset(s_tx, 0, 16);
    s_tx[0] = 0x0F; s_tx[1] = 0xC0;
    sd_txrx(s_tx, s_rx, 16);
    sd_cs(false);
    ESP_LOGI(TAG, "0x0F status    -> %02X", s_rx[3]);
}

bool ext_flash_selftest(void) {
    if (!ext_flash_init()) return false;
    uint8_t id[3] = {0};
    ext_flash_read_jedec(id);
    ESP_LOGI(TAG, "CID MID/OID = %02X %02X %02X", id[0], id[1], id[2]);
    return s_blocks > 0;
}
