// Copyright 2023 Christopher Courtney, aka Drashna Jael're  (@drashna) <drashna@live.com>
// SPDX-License-Identifier: GPL-3.0-or-later

#include "i2c_master.h"
#include "community_modules.h"
#include "eeconfig.h"
#include "debug.h"
#include "timer.h"
#include "wait.h"

ASSERT_COMMUNITY_MODULES_MIN_API_VERSION(1, 1, 3);

#ifndef I2C_SCANNER_TIMEOUT
#    define I2C_SCANNER_TIMEOUT 50
#endif // I2C_SCANNER_TIMEOUT

typedef struct i2c_scanner_config_t {
    bool enabled;
} i2c_scanner_config_t;

static i2c_scanner_config_t i2c_scanner;

/**
 * @brief Read the I2C scanner configuration from EEPROM.
 *
 * @param value Pointer to the i2c_scanner_config_t structure to store the configuration.
 */
void eeconfig_read_i2c_scanner(i2c_scanner_config_t *value) {
    eeconfig_read_i2c_scanner_datablock(value, 0, sizeof(i2c_scanner_config_t));
}

/**
 * @brief Update the I2C scanner configuration in EEPROM.
 *
 * @param value Pointer to the i2c_scanner_config_t structure containing the new configuration.
 */
void eeconfig_update_i2c_scanner(i2c_scanner_config_t *value) {
    eeconfig_update_i2c_scanner_datablock(value, 0, sizeof(i2c_scanner_config_t));
}

EECONFIG_DEBOUNCE_HELPER(i2c_scanner, i2c_scanner);

#if defined(HAPTIC_ENABLE) && defined(HAPTIC_DRV2605L)
typedef struct {
    uint32_t run_time;
    uint16_t elapsed;
    uint8_t  status;
    uint8_t  go;
    bool     write_failed;
    bool     go_read_failed;
    bool     status_read_failed;
    bool     valid;
} haptic_diagnostics_cache_t;

static void print_haptic_diagnostics(const haptic_diagnostics_cache_t *cache, bool cached) {
    if (cached) {
        dprintf("drv diag: cached result\n");
    }

    if (cache->write_failed) {
        dprintf("drv diag: write failed\n");
        return;
    }

    if (cache->go_read_failed) {
        dprintf("drv diag: GO read failed\n");
    }

    dprintf("diag took %u ms, go=%u\n", cache->elapsed, cache->go & 1);

    if (cache->status_read_failed) {
        dprintf("drv diag: status read failed\n");
        return;
    }

    dprintf("drv status: 0x%02X, device id %u%s\n", cache->status, cache->status >> 5,
            (cache->status >> 5) == 7 ? " (DRV2605L)" : " (unexpected)");

    if (cache->status & (1 << 4)) dprintf("  ILLEGAL_ADDR: illegal address flag\n");
    if (cache->status & (1 << 3)) dprintf("  DIAG_RESULT: FAILED, check motor, wiring, ERM/LRA setting\n");
    if (cache->status & (1 << 2)) dprintf("  FB_STS: feedback loop couldn't track the motor\n");
    if (cache->status & (1 << 1)) dprintf("  OVER_TEMP: chip is overheating\n");
    if (cache->status & (1 << 0)) dprintf("  OC_DETECT: overcurrent, check for a short\n");

    if (!(cache->status & (1 << 3))) dprintf("  diagnostic passed\n");
}

/**
 * @brief Perform haptic diagnostics for the DRV2605L.
 */
static void do_haptic_diagnostics(void) {
    static haptic_diagnostics_cache_t cache;
    const uint8_t                     addr = 0x5A << 1;
    uint8_t                           mode = 0x06; // diagnostics mode, standby off

    if (cache.valid && timer_elapsed32(cache.run_time) < 60000) {
        print_haptic_diagnostics(&cache, true);
        return;
    }

    cache = (haptic_diagnostics_cache_t){
        .run_time = timer_read32(),
        .go       = 1,
        .valid    = true,
    };

    if (i2c_write_register(addr, 0x01, &mode, 1, 100) != I2C_STATUS_SUCCESS ||
        i2c_write_register(addr, 0x0C, &cache.go, 1, 100) != I2C_STATUS_SUCCESS) {
        cache.write_failed = true;
        print_haptic_diagnostics(&cache, false);
        return;
    }

    uint16_t start = timer_read();
    do {
        wait_ms(10);
        if (i2c_read_register(addr, 0x0C, &cache.go, 1, 100) != I2C_STATUS_SUCCESS) {
            cache.go_read_failed = true;
            break;
        }
    } while ((cache.go & 1) && timer_elapsed(start) < 5000);

    cache.elapsed = timer_elapsed(start);

    if (i2c_read_register(addr, 0x00, &cache.status, 1, 100) != I2C_STATUS_SUCCESS) {
        cache.status_read_failed = true;
    }
    print_haptic_diagnostics(&cache, false);

    mode = 0x00; // back to internal trigger
    i2c_write_register(addr, 0x01, &mode, 1, 100);
}
#endif // defined(HAPTIC_ENABLE) && defined(HAPTIC_DRV2605L)

/**
 * @brief Perform a scan for I2C devices.
 */
static void do_scan(void) {
    if (!i2c_scanner.enabled) {
        return;
    }
    uint8_t nDevices = 0;

    xprintf("Scanning for I2C Devices...\n");

    for (uint8_t address = 1; address < 127; address++) {
        // The i2c_scanner uses the return value of
        // i2c_ping_address to see if a device did acknowledge to the address.
        i2c_status_t error = i2c_ping_address(address << 1, I2C_SCANNER_TIMEOUT);
        if (error == I2C_STATUS_SUCCESS) {
            xprintf("  I2C device found at address 0x%02X\n", address);
            nDevices++;
#if defined(HAPTIC_ENABLE) && defined(HAPTIC_DRV2605L)
            if (address == 0x5A) {
                do_haptic_diagnostics();
            }
#endif // defined(HAPTIC_ENABLE) && defined(HAPTIC_DRV2605L)
        } else {
            // xprintf("  Unknown error (%u) at address 0x%02X\n", error, address);
        }
    }

    if (nDevices == 0) {
        xprintf("No I2C devices found\n");
    }
}

/**
 * @brief Perform housekeeping tasks for the I2C scanner.
 *
 */
void housekeeping_task_i2c_scanner(void) {
    static uint16_t scan_timer = 0;

    if (timer_elapsed(scan_timer) > 5000) {
        do_scan();
        scan_timer = timer_read();
    }
    eeconfig_flush_i2c_scanner_task(1000);
    housekeeping_task_i2c_scanner_kb();
}

/**
 * @brief Initialize the I2C scanner.
 */
void keyboard_post_init_i2c_scanner(void) {
    i2c_init();

    eeconfig_init_i2c_scanner();

    keyboard_post_init_i2c_scanner_kb();
}

/**
 * @brief Get the enabled status of the I2C scanner.
 *
 * @return true if enabled, false otherwise
 */
bool i2c_scanner_get_enabled(void) {
    return i2c_scanner.enabled;
}

/**
 * @brief Set the enabled status of the I2C scanner.
 *
 * @param enable true to enable, false to disable
 */
void i2c_scanner_set_enabled(bool enable) {
    i2c_scanner.enabled = enable;
    eeconfig_flag_i2c_scanner(true);
}
