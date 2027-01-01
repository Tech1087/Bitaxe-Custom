#include "vr_frequency.h"
#include "autotune.h"
#include "esp_heap_caps.h"
#include <inttypes.h>
#include <math.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "global_state.h"
#include "nvs_config.h"
#include "vcore.h"
#include "thermal.h"
#include "power.h"
#include "asic.h"
#include "asic_common.h"
#include "utils.h"
#include "asic_init.h"
#include "asic_reset.h"
#include "create_jobs_task.h"
#include "driver/uart.h"

#define POLL_RATE 100
#define MAX_TEMP 90.0
#define THROTTLE_TEMP 75.0
#define SAFE_TEMP 45.0
// A failed temperature read returns -1, which no overheat check can catch. While
// the ASIC is running, a sensor that keeps failing this long stops mining.
#define SENSOR_LOSS_MS 3000

#define VOLTAGE_START_THROTTLE 4900
#define VOLTAGE_MIN_THROTTLE 3500
#define VOLTAGE_RANGE (VOLTAGE_START_THROTTLE - VOLTAGE_MIN_THROTTLE)

#define TPS546_THROTTLE_TEMP 105.0
#define TPS546_MAX_TEMP 145.0

#define ASIC_REDUCTION 100.0

#define HEALTH_LOG_FIRST_US (60 * 1000000LL)
#define HEALTH_LOG_PERIOD_US (600 * 1000000LL)
#define VR_COMPARE_PERIOD_US (10LL * 60 * 1000000)

static const char * TAG = "power_management";

// What the regulator and the chip were last told
static uint16_t s_applied_mv;
static float s_applied_mhz;

// The saved settings, unless the auto tuner is trying others right now
static void wanted_settings(GlobalState * GLOBAL_STATE, float * mhz, uint16_t * mv)
{
    if (GLOBAL_STATE->SELF_TEST_MODULE.is_active) {
        *mhz = GLOBAL_STATE->DEVICE_CONFIG.family.asic.default_frequency_mhz;
        *mv = GLOBAL_STATE->DEVICE_CONFIG.family.asic.default_voltage_mv;
        return;
    }
    *mhz = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    *mv = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    autotune_get_target(mhz, mv);
}

static void mining_stop(GlobalState * GLOBAL_STATE)
{
    ESP_LOGI(TAG, "Stopping mining");

    // Wind frequency down to 50 MHz before cutting power. This also updates
    // the transition tracker so the ramp starts from 50 MHz on next start,
    // rather than the stale pre-reset frequency.
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value = 50;
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate = 0;

    ASIC_set_frequency(GLOBAL_STATE);

    // Cut ASIC power and hold in reset
    VCORE_set_voltage(GLOBAL_STATE, 0.0f);
    asic_hold_reset_low();

    // Mark uninitialized immediately so tasks stop issuing UART commands
    GLOBAL_STATE->ASIC_initalized = false;

    // Give tasks time to complete any in-progress UART operation
    vTaskDelay(500 / portTICK_PERIOD_MS);

    // Flush any stale data from the UART buffers
    uart_flush(UART_NUM_1);
    vTaskDelay(100 / portTICK_PERIOD_MS);

    ESP_LOGI(TAG, "Mining stopped");
}

static uint8_t mining_start(GlobalState * GLOBAL_STATE)
{
    ESP_LOGI(TAG, "Starting mining");

    POWER_MANAGEMENT_init_frequency(GLOBAL_STATE);
    s_applied_mhz = GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value;

    float frequency;
    uint16_t voltage;
    wanted_settings(GLOBAL_STATE, &frequency, &voltage);
    VCORE_set_voltage(GLOBAL_STATE, (double) voltage / 1000.0);
    s_applied_mv = voltage;

    // Wait for voltage to stabilize before touching the ASIC
    vTaskDelay(500 / portTICK_PERIOD_MS);

    // Clear any accumulated UART garbage before init
    uart_flush(UART_NUM_1);
    vTaskDelay(100 / portTICK_PERIOD_MS);

    // Stabilization delay of 2000ms prevents race conditions where tasks are
    // just starting to use the ASIC while power management tries to change frequency
    uint8_t chip_count = asic_initialize(GLOBAL_STATE, ASIC_INIT_RECOVERY, 2000);

    if (chip_count > 0) {
        ESP_LOGI(TAG, "Mining started successfully (%d chip(s))", chip_count);
    } else {
        ESP_LOGE(TAG, "Mining start failed - ASIC not detected");
    }

    return chip_count;
}

static float expected_hashrate(GlobalState * GLOBAL_STATE)
{
    return GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value * GLOBAL_STATE->DEVICE_CONFIG.family.asic.small_core_count * GLOBAL_STATE->DEVICE_CONFIG.family.asic_count / 1000.0;
}

float POWER_MANAGEMENT_get_nominal_hashrate(const GlobalState * GLOBAL_STATE)
{
    if (GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate > 0.0f) {
        return GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate;
    }

    float freq = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    if (freq <= 0.0f) {
        freq = (float)GLOBAL_STATE->DEVICE_CONFIG.family.asic.default_frequency_mhz;
    }

    return (freq * (float)GLOBAL_STATE->DEVICE_CONFIG.family.asic.small_core_count * (float)GLOBAL_STATE->DEVICE_CONFIG.family.asic_count) / 1000.0f;
}

void POWER_MANAGEMENT_init_frequency(GlobalState * GLOBAL_STATE)
{
    float frequency = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
    uint16_t voltage;
    autotune_get_target(&frequency, &voltage);

    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value = frequency;
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.actual_frequency = 50.0;
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate = expected_hashrate(GLOBAL_STATE);
    
    char expected_hashrate_str[16] = {0};
    suffixString(GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate * 1e9, expected_hashrate_str, sizeof(expected_hashrate_str), 0);
    ESP_LOGI(TAG, "ASIC Frequency: %g MHz, Expected hashrate: %sH/s", frequency, expected_hashrate_str);
}

static void apply_voltage(GlobalState * GLOBAL_STATE, uint16_t millivolts)
{
    if (millivolts == s_applied_mv) return;
    ESP_LOGI(TAG, "setting new vcore voltage to %umV", millivolts);
    VCORE_set_voltage(GLOBAL_STATE, (double) millivolts / 1000.0);
    s_applied_mv = millivolts;
}

static void log_vr(const vr_state_t *vr)
{
    static const char *const names[VR_MODE_COUNT] = { "Auto", "Follow clock", "Fixed" };
    ESP_LOGI(TAG, "VR frequency: %s%s, %.0f Hz (register %" PRIu32 ", %.3f ms per version)",
             vr->mode < VR_MODE_COUNT ? names[vr->mode] : "?", vr->compare ? " (comparing)" : "",
             vr_reg_to_hz(vr->active_reg), vr->active_reg, vr->active_reg / (double)VR_TICKS_PER_MS);
}

/* Free memory that keeps shrinking from line to line would be a leak. */
static void log_health(GlobalState *GLOBAL_STATE)
{
    ESP_LOGI(TAG, "Health: up %lld min, internal memory %u KB free (lowest %u, largest block %u), PSRAM %u KB free, Wi-Fi drops %" PRIu32,
             esp_timer_get_time() / 60000000,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             GLOBAL_STATE->SYSTEM_MODULE.wifi_stats.drops);
    log_vr(&GLOBAL_STATE->VR);
}

void POWER_MANAGEMENT_task(void * pvParameters)
{
    ESP_LOGI(TAG, "Starting");

    GlobalState * GLOBAL_STATE = (GlobalState *) pvParameters;

    PowerManagementModule * power_management = &GLOBAL_STATE->POWER_MANAGEMENT_MODULE;
    SystemModule * sys_module = &GLOBAL_STATE->SYSTEM_MODULE;

    POWER_MANAGEMENT_init_frequency(GLOBAL_STATE);
    int64_t vr_compare_switch_us = 0;
    int64_t next_health_us = HEALTH_LOG_FIRST_US;
    
    s_applied_mhz = power_management->frequency_value;

    vTaskDelay(500 / portTICK_PERIOD_MS);

    uint16_t last_known_asic_voltage = 0;
    float last_known_asic_frequency = 0.0;
    bool is_paused = false;
    int sensor_lost_ms = 0;

    while (1) {
        if (GLOBAL_STATE->SELF_TEST_MODULE.is_finished) {
            ESP_LOGI(TAG, "Stopped");
            vTaskDelete(NULL);
            return;
        }

        power_management->voltage = Power_get_input_voltage(GLOBAL_STATE);
        Power_get_output(GLOBAL_STATE, &power_management->power, &power_management->current);
        power_management->core_voltage = VCORE_get_voltage_mv(GLOBAL_STATE);

        power_management->chip_temp_avg = Thermal_get_chip_temp(GLOBAL_STATE);
        power_management->chip_temp2_avg = Thermal_get_chip_temp2(GLOBAL_STATE);

        power_management->vr_temp = Power_get_vreg_temp(GLOBAL_STATE);
        // User pause, hardware fault, or all pools unreachable
        bool wants_stop = sys_module->mining_paused || sys_module->hardware_fault || sys_module->pools_unavailable;
        if (wants_stop && !is_paused) {
            mining_stop(GLOBAL_STATE);
            is_paused = true;
        } else if (!wants_stop && is_paused) {
            mining_start(GLOBAL_STATE);
            is_paused = false;
        } else if (autotune_take_chip_restart() && !is_paused) {
            ESP_LOGW(TAG, "Restarting the chip after a failed tuning test");
            mining_stop(GLOBAL_STATE);
            mining_start(GLOBAL_STATE);
        }

        // If we've paused or have a hardware fault, skip doing anything else
        if (is_paused || sys_module->hardware_fault) {
            vTaskDelay(POLL_RATE / portTICK_PERIOD_MS);
            continue;
        }

        if (GLOBAL_STATE->ASIC_initalized && !GLOBAL_STATE->SELF_TEST_MODULE.is_active && power_management->chip_temp_avg < 0) {
            sensor_lost_ms += POLL_RATE;
            if (sensor_lost_ms >= SENSOR_LOSS_MS) {
                ESP_LOGE(TAG, "ASIC temperature sensor not responding for %d ms, stopping", sensor_lost_ms);
                sys_module->hardware_fault = true;
                snprintf(sys_module->hardware_fault_msg, sizeof(sys_module->hardware_fault_msg), "ASIC temperature sensor not responding");
                sensor_lost_ms = 0;
                vTaskDelay(POLL_RATE / portTICK_PERIOD_MS);
                continue;
            }
        } else {
            sensor_lost_ms = 0;
        }

        bool asic_overheat =
            power_management->chip_temp_avg > THROTTLE_TEMP
            || power_management->chip_temp2_avg > THROTTLE_TEMP;

        if ((power_management->vr_temp > TPS546_THROTTLE_TEMP || asic_overheat) && (power_management->frequency_value > 50 || power_management->voltage > 1000)) {
            if (power_management->chip_temp2_avg > 0) {
                ESP_LOGE(TAG, "OVERHEAT! VR: %fC ASIC1: %fC ASIC2: %fC", power_management->vr_temp, power_management->chip_temp_avg, power_management->chip_temp2_avg);
            } else {
                ESP_LOGE(TAG, "OVERHEAT! VR: %fC ASIC: %fC", power_management->vr_temp, power_management->chip_temp_avg);
            }

            // A setting the tuner chose is replaced by the tuner. The user's own is lowered below.
            bool tuner_handles_it = autotune_on_overheat(fmaxf(power_management->chip_temp_avg, power_management->chip_temp2_avg),
                                                         power_management->vr_temp);
            last_known_asic_voltage = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
            last_known_asic_frequency = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
            // Intentionally left in manual at 100% after recovery, so the user notices the device overheated.
            if (!tuner_handles_it) {
                nvs_config_set_bool(NVS_CONFIG_AUTO_FAN_SPEED, false);
                nvs_config_set_u16(NVS_CONFIG_MANUAL_FAN_SPEED, 100);
            }
            nvs_config_set_bool(NVS_CONFIG_OVERHEAT_MODE, true);
            ESP_LOGW(TAG, "Entering safe mode due to overheat condition. System operation halted.");
            mining_stop(GLOBAL_STATE);
            
            // Note: ASIC temperature readings are invalid when ASIC is powered down (returns -1)
            // For 600-series boards that use ASIC thermal diode, we rely on VR temp and fixed cooling time
            // For boards with EMC internal temp sensor, readings remain valid
            bool asic_temp_valid = GLOBAL_STATE->DEVICE_CONFIG.emc_internal_temp;
            int cooling_cycles = 0;
            const int MIN_COOLING_CYCLES = 6; // Minimum 30 seconds cooling
            
            while (cooling_cycles < MIN_COOLING_CYCLES || power_management->vr_temp > TPS546_THROTTLE_TEMP - 10) {
                vTaskDelay(5000 / portTICK_PERIOD_MS); // Wait 5 seconds
                cooling_cycles++;
                
                power_management->vr_temp = Power_get_vreg_temp(GLOBAL_STATE);
                
                // Only check ASIC temps if they're valid (not using ASIC thermal diode)
                if (asic_temp_valid) {
                    power_management->chip_temp_avg = Thermal_get_chip_temp(GLOBAL_STATE);
                    power_management->chip_temp2_avg = Thermal_get_chip_temp2(GLOBAL_STATE);
                    ESP_LOGW(TAG, "Safe mode active (cycle %d) - VR: %.1f°C ASIC1: %.1f°C ASIC2: %.1f°C",
                             cooling_cycles, power_management->vr_temp, power_management->chip_temp_avg, power_management->chip_temp2_avg);
                    
                    // Continue if ASIC temps still too high
                    if (power_management->chip_temp_avg >  SAFE_TEMP || power_management->chip_temp2_avg > SAFE_TEMP) {
                        cooling_cycles = 0; // Reset cycle count if still hot
                    }
                } else {
                    // For boards using ASIC thermal diode (600 series), rely on VR temp and time
                    ESP_LOGW(TAG, "Safe mode active (cycle %d/%d) - VR: %.1f°C (ASIC temps unavailable while powered down)",
                             cooling_cycles, MIN_COOLING_CYCLES, power_management->vr_temp);
                }
            }
            ESP_LOGI(TAG, "Temperature normalized after %d cooling cycles. Reinitializing ASIC...", cooling_cycles);
            
            uint16_t reduced_voltage = last_known_asic_voltage > ASIC_REDUCTION ? last_known_asic_voltage - ASIC_REDUCTION : 1000;
            float reduced_asic_frequency = last_known_asic_frequency > ASIC_REDUCTION ? last_known_asic_frequency - ASIC_REDUCTION : 400.0;

            // Never drop below the regulator's minimum core voltage. TPS546_set_vout()
            // rejects anything lower (out of range), which leaves the VR stuck in a
            // "power fault" — and the invalid value is persisted to NVS, so it survives
            // reboots. Frequency reduction still provides the cooling headroom.
            int16_t min_voltage = VCORE_get_voltage_min_mv(GLOBAL_STATE);
            if (min_voltage > 0 && reduced_voltage < min_voltage) {
                reduced_voltage = (uint16_t) min_voltage;
            }

            if (tuner_handles_it) {
                reduced_voltage = last_known_asic_voltage;
                reduced_asic_frequency = last_known_asic_frequency;
            } else {
                nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, reduced_voltage);
                nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, reduced_asic_frequency);
            }

            ESP_LOGI(TAG, "Restoring at %s settings: %umV (was %umV), %.0f MHz (was %.0f MHz)", tuner_handles_it ? "stable" : "reduced",
                     reduced_voltage, last_known_asic_voltage, reduced_asic_frequency, last_known_asic_frequency);

            uint8_t chip_count = mining_start(GLOBAL_STATE);

            if (chip_count > 0) {
                // Frequency reduction will now be applied by normal power management loop
                nvs_config_set_bool(NVS_CONFIG_OVERHEAT_MODE, false);
                ESP_LOGI(TAG, "Resuming normal operation. Reduced frequency (%.0f MHz) will be applied automatically.", reduced_asic_frequency);
            }
        }

        uint16_t core_voltage;
        float asic_frequency;
        wanted_settings(GLOBAL_STATE, &asic_frequency, &core_voltage);

        // Going faster, the voltage rises first. Going slower, it falls last, so
        // the chip never runs a high clock on a voltage meant for a lower one.
        bool slower = asic_frequency < s_applied_mhz;
        if (!slower) apply_voltage(GLOBAL_STATE, core_voltage);

        if (asic_frequency != s_applied_mhz) {
            ESP_LOGI(TAG, "New ASIC frequency requested: %g MHz (current: %g MHz)", asic_frequency, s_applied_mhz);
            
            power_management->frequency_value = asic_frequency;
            power_management->expected_hashrate = expected_hashrate(GLOBAL_STATE);

            ASIC_set_frequency(GLOBAL_STATE);
            uint8_t difficulty_power = calculate_effective_asic_difficulty(power_management->expected_hashrate);
            ASIC_set_difficulty(GLOBAL_STATE, difficulty_power);
            if (GLOBAL_STATE->create_jobs_task_handle != NULL) {
                // Without overwrite: new work that is already waiting matters more
                xTaskNotify(GLOBAL_STATE->create_jobs_task_handle, CREATE_JOBS_NOTIFY_REFRESH, eSetValueWithoutOverwrite);
            }
            
            s_applied_mhz = asic_frequency;
        }
        if (slower) apply_voltage(GLOBAL_STATE, core_voltage);

        // Version-rolling settings, and the timed switch while comparing modes
        vr_state_t *vr = &GLOBAL_STATE->VR;
        uint16_t vr_mode = nvs_config_get_u16(NVS_CONFIG_VR_MODE);
        uint16_t vr_hz = nvs_config_get_u16(NVS_CONFIG_VR_FREQUENCY);
        if (vr->compare) {
            int64_t now_us = esp_timer_get_time();
            vr_mode = vr->mode;
            if (vr_compare_switch_us == 0 || now_us >= vr_compare_switch_us) {
                vr_mode = (vr->mode == VR_MODE_AUTO) ? VR_MODE_FOLLOW_CLOCK : VR_MODE_AUTO;
                vr_compare_switch_us = now_us + VR_COMPARE_PERIOD_US;
            }
        } else {
            vr_compare_switch_us = 0;
        }
        if (GLOBAL_STATE->ASIC_initalized && (vr_mode != vr->mode || vr_hz != vr->base_hz)) {
            vr->mode = vr_mode;
            vr->base_hz = vr_hz;
            ASIC_apply_version_rolling(GLOBAL_STATE);
            log_vr(vr);
            // Fresh work, so the chips do not repeat part of the present job
            if (GLOBAL_STATE->create_jobs_task_handle != NULL) {
                xTaskNotify(GLOBAL_STATE->create_jobs_task_handle, CREATE_JOBS_NOTIFY_REFRESH, eSetValueWithoutOverwrite);
            }
        }

        // Check for changing of overheat mode
        bool new_overheat_mode = nvs_config_get_bool(NVS_CONFIG_OVERHEAT_MODE);
        
        if (new_overheat_mode != sys_module->overheat_mode) {
            sys_module->overheat_mode = new_overheat_mode;
            ESP_LOGI(TAG, "Overheat mode updated to: %d", sys_module->overheat_mode);
        }

        VCORE_check_fault(GLOBAL_STATE);

        if (esp_timer_get_time() >= next_health_us) {
            next_health_us += HEALTH_LOG_PERIOD_US;
            log_health(GLOBAL_STATE);
        }

        // looper:
        vTaskDelay(POLL_RATE / portTICK_PERIOD_MS);
    }
}
