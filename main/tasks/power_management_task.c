#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "global_state.h"
#include "operations.h"
#include "nvs_config.h"
#include "vcore.h"
#include "thermal.h"
#include "power.h"
#include "asic.h"
#include "utils.h"
#include "asic_init.h"
#include "asic_reset.h"
#include "difficulty_controller.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include <string.h>
#include <stdio.h>

#define POLL_RATE 100
#define MAX_TEMP 90.0
#define THROTTLE_TEMP 75.0
#define SAFE_TEMP 45.0

#define VOLTAGE_START_THROTTLE 4900
#define VOLTAGE_MIN_THROTTLE 3500
#define VOLTAGE_RANGE (VOLTAGE_START_THROTTLE - VOLTAGE_MIN_THROTTLE)

#define TPS546_THROTTLE_TEMP 105.0
#define TPS546_MAX_TEMP 145.0

#define ASIC_REDUCTION 100.0

static const char * TAG = "power_management";

static void mining_stop(GlobalState * GLOBAL_STATE)
{
    ESP_LOGI(TAG, "Stopping mining");

    // Wind frequency down to 50 MHz before cutting power. This also updates
    // the transition tracker so the ramp starts from 50 MHz on next start,
    // rather than the stale pre-reset frequency.
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value = 50;
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate = 0;

    ASIC_set_frequency(GLOBAL_STATE);
    ASIC_set_nonce_space(GLOBAL_STATE);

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

static void mining_emergency_stop(GlobalState *g)
{
    g->ASIC_initalized = false;
    asic_hold_reset_low();
    if (VCORE_set_voltage(g, 0.0f) != ESP_OK) {
        g->SYSTEM_MODULE.hardware_fault = true;
        snprintf(g->SYSTEM_MODULE.hardware_fault_msg, sizeof(g->SYSTEM_MODULE.hardware_fault_msg),
                 "AutoTune: failed to disable VCORE");
        ESP_LOGE(TAG, "Emergency power-off failed; disconnect power");
    }
    g->POWER_MANAGEMENT_MODULE.frequency_value = 50;
    g->POWER_MANAGEMENT_MODULE.actual_frequency = 50;
    g->POWER_MANAGEMENT_MODULE.expected_hashrate = 0;
    vTaskDelay(pdMS_TO_TICKS(500));
    uart_flush(UART_NUM_1);
}

static uint8_t mining_start(GlobalState * GLOBAL_STATE)
{
    ESP_LOGI(TAG, "Starting mining");

    // Restore voltage from NVS
    uint16_t voltage = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
    VCORE_set_voltage(GLOBAL_STATE, (double) voltage / 1000.0);

    // Wait for voltage to stabilize before touching the ASIC
    vTaskDelay(500 / portTICK_PERIOD_MS);

    // Clear any accumulated UART garbage before init
    uart_flush(UART_NUM_1);
    vTaskDelay(100 / portTICK_PERIOD_MS);

    POWER_MANAGEMENT_init_frequency(GLOBAL_STATE);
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

static portMUX_TYPE at_lock = portMUX_INITIALIZER_UNLOCKED;
static AtState at_state;
static AtState at_public;
static int at_pending = -1;
static bool at_busy;
static float at_manual_frequency;
static uint16_t at_manual_voltage;
static int64_t at_last_sample;
static AtPoint at_applied;
static int64_t stable_since;
static bool recorded;
static AtState daytime;
static bool restore_day;

AtState POWER_AUTOTUNE_status(void)
{
    portENTER_CRITICAL(&at_lock);
    AtState result = at_public;
    portEXIT_CRITICAL(&at_lock);
    return result;
}

bool POWER_AUTOTUNE_busy(void)
{
    portENTER_CRITICAL(&at_lock);
    bool result = at_busy || at_pending > AT_OFF;
    portEXIT_CRITICAL(&at_lock);
    return result;
}

bool POWER_AUTOTUNE_request(AtProfile profile)
{
    if (profile < AT_OFF || profile > AT_PERFORMANCE) return false;
    portENTER_CRITICAL(&at_lock);
    bool allowed = at_pending == -1 && (profile == AT_OFF || !at_busy);
    if (allowed) {
        at_pending = profile;
        if (profile != AT_OFF) at_busy = true;
    }
    portEXIT_CRITICAL(&at_lock);
    return allowed;
}

static void at_publish(void)
{
    portENTER_CRITICAL(&at_lock);
    at_public = at_state;
    at_busy = at_state.phase != AT_IDLE || at_pending > AT_OFF;
    portEXIT_CRITICAL(&at_lock);
}

bool POWER_AUTOTUNE_supported(const GlobalState *g)
{
    return g->DEVICE_CONFIG.family.id == GAMMA_V2 &&
        g->DEVICE_CONFIG.family.asic.id == BM1370 &&
        g->DEVICE_CONFIG.family.asic_count == 1 &&
        g->DEVICE_CONFIG.family.nominal_voltage == 12 &&
        g->DEVICE_CONFIG.TPS546 && g->DEVICE_CONFIG.board_version &&
        strcmp(g->DEVICE_CONFIG.board_version, "601a") == 0;
}

static bool at_apply(GlobalState *g, AtPoint p)
{
    if (!at_point_valid(p)) return false;
    PowerManagementModule *m = &g->POWER_MANAGEMENT_MODULE;
    if (p.mhz < m->frequency_value) {
        m->frequency_value = p.mhz;
        m->expected_hashrate = expected_hashrate(g);
        ASIC_set_frequency(g);
        ASIC_set_nonce_space(g);
        difficulty_controller_update(g);
        if (!isfinite(m->actual_frequency) || fabsf(m->actual_frequency - p.mhz) > 5) return false;
    }
    if (VCORE_set_voltage(g, p.mv / 1000.0f) != ESP_OK) return false;
    if (p.mhz != m->frequency_value) {
        m->frequency_value = p.mhz;
        m->expected_hashrate = expected_hashrate(g);
        ASIC_set_frequency(g);
        ASIC_set_nonce_space(g);
        difficulty_controller_update(g);
    }
    if (!isfinite(m->actual_frequency) || fabsf(m->actual_frequency - p.mhz) > 5) return false;
    at_applied = p;
    at_last_sample = esp_timer_get_time();
    ESP_LOGI(TAG, "AutoTune: %u MHz / %u mV", p.mhz, p.mv);
    return true;
}

static AtSample at_read(GlobalState *g, int64_t now)
{
    PowerManagementModule *m = &g->POWER_MANAGEMENT_MODULE;
    HashrateMonitorModule *hm = &g->HASHRATE_MONITOR_MODULE;
    AtSample sample = {
        .chip = m->chip_temp_avg, .vr = m->vr_temp, .vin = m->voltage,
        .core = m->core_voltage, .current = m->current, .power = m->power,
        .rpm = m->fan_rpm, .actual = m->actual_frequency,
    };
    if (hm->is_initialized) {
        pthread_mutex_lock(&hm->lock);
        measurement_t total = hm->total_measurement[0];
        measurement_t errors = hm->error_measurement[0];
        pthread_mutex_unlock(&hm->lock);
        sample.hash = total.hashrate;
        sample.error = total.hashrate > 0 ? errors.hashrate / total.hashrate * 100 : NAN;
        uint64_t stamp = (uint64_t)now;
        sample.fresh = total.time_us > 0 && errors.time_us > 0 &&
            stamp >= total.time_us && stamp >= errors.time_us &&
            stamp - total.time_us < 5000000 && stamp - errors.time_us < 5000000;
    }
    return sample;
}

/* Called only by the power task, before normal manual control. */
static bool at_control(GlobalState *g, bool paused)
{
    SystemModule *sys = &g->SYSTEM_MODULE;
    portENTER_CRITICAL(&at_lock);
    int command = at_pending;
    at_pending = -1;
    portEXIT_CRITICAL(&at_lock);

    if (command == AT_OFF) {
        if (at_state.phase != AT_IDLE) {
            sys->mining_paused = true;
        }
        at_state = (AtState){ .reason = "Manual settings" };
        at_publish();
        return false;
    }
    int64_t now = esp_timer_get_time();
    AtPhase initial_phase=at_state.phase;
    if (command > AT_OFF && at_state.phase == AT_IDLE) {
        AtPoint recovered;
        bool revalidate=ops_take_saved(command,&recovered);
        at_manual_frequency = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
        at_manual_voltage = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
        AtPoint manual = { 0, at_manual_voltage };
        if (isfinite(at_manual_frequency) && at_manual_frequency >= 400 && at_manual_frequency <= 625) {
            manual.mhz = (uint16_t)at_manual_frequency;
        }
        if (!POWER_AUTOTUNE_supported(g) || paused || !g->ASIC_initalized || sys->mining_paused ||
            sys->hardware_fault || sys->power_fault || sys->pools_unavailable || sys->is_firmware_update ||
            sys->overheat_mode || g->SELF_TEST_MODULE.is_active ||
            !isfinite(at_manual_frequency) || at_manual_frequency != manual.mhz ||
            !at_point_valid(manual)) {
            at_state.reason = "Cannot start: check board, manual settings and mining status";
            at_publish();
            return false;
        }
        AtSample m = at_read(g, now);
        if (at_hard_fault(m) || !m.fresh || !isfinite(m.rpm) || m.rpm < 300 ||
            m.chip > 65 || m.vr > 85) {
            at_state.reason = "Cannot start: unsafe or missing telemetry";
            at_publish();
            return false;
        }
        at_begin(&at_state, command);
        if (revalidate) {
            at_state.point=recovered;
            at_state.phase=AT_ROLLBACK;
            at_state.reason="Revalidating saved point";
        }
        restore_day=false;
        recorded=false;
        stable_since=0;
        if (ops_quiet()) {
            daytime=at_state;
            restore_day=true;
            at_state.point.mhz=450;
            at_state.quiet=true;
        }
        if (!at_apply(g, at_state.point)) at_halt(&at_state, "Failed to apply baseline");
    }
    if (at_state.phase == AT_IDLE) return false;
    if (at_state.phase != AT_HALTED) {
        if (sys->hardware_fault || sys->power_fault || !g->ASIC_initalized ||
            sys->mining_paused || sys->pools_unavailable || sys->is_firmware_update ||
            nvs_config_get_bool(NVS_CONFIG_OVERHEAT_MODE) ||
            nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY) != at_manual_frequency ||
            nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE) != at_manual_voltage) {
            at_halt(&at_state, "Mining interrupted or configuration changed");
        } else {
            AtSample m = at_read(g, now);
            if (at_hard_fault(m)) {
                at_halt(&at_state, "Electrical or thermal safety limit");
            } else if (now - at_last_sample >= 1000000) {
                at_last_sample = now;
                OpsSettings config=ops_get();
                AtPoint before=at_state.point;
                AtPhase previous=at_state.phase;
                bool quiet=ops_quiet();
                bool measured=false;
                if (quiet!=at_state.quiet && quiet) {
                    daytime=at_state;
                    restore_day=true;
                    at_begin(&at_state,daytime.profile);
                    at_state.quiet=true;
                    at_state.point=(AtPoint){before.mhz<450 ? before.mhz : 450,before.mv};
                    at_state.reason="Quiet hours";
                } else if (!quiet && restore_day && at_state.phase==AT_STABLE &&
                           m.chip<60 && m.vr<80 && m.power<fminf(config.cap,at_power_limit(daytime.profile)) &&
                           m.fresh && isfinite(m.rpm) && m.rpm>=300 && isfinite(m.error) && m.error<=0.1f &&
                           isfinite(m.hash) && m.hash>=before.mhz*2.04f*0.95f) {
                    at_state=daytime;
                    restore_day=false;
                    at_reset_window(&at_state);
                    at_state.reason="Revalidating daytime profile";
                } else {
                    at_state.cap=config.cap;
                    at_state.efficient=config.efficient;
                    at_sample(&at_state,m);
                    measured=at_state.has_stable && at_state.stable.mhz==before.mhz &&
                        at_state.stable.mv==before.mv && at_state.phase!=AT_HALTED;
                }
                bool moved=before.mhz!=at_state.point.mhz || before.mv!=at_state.point.mv;
                if (moved || previous!=at_state.phase) {
                    if(at_state.phase!=AT_HALTED)
                        ops_trial(before,measured ? at_state.last_jth : 0,measured ? "validated" : at_state.reason);
                    stable_since=0;
                    recorded=false;
                }
                if (at_state.phase==AT_STABLE && !at_state.quiet && !recorded && !moved) {
                    if (!stable_since) stable_since=now;
                    if (now-stable_since >= 86400000000LL) {
                        ops_save(at_state.profile,at_state.point);
                        recorded=true;
                    }
                }
                if (at_state.phase != AT_HALTED &&
                    (at_state.point.mhz != at_applied.mhz || at_state.point.mv != at_applied.mv) &&
                    !at_apply(g, at_state.point)) at_halt(&at_state, "Failed to apply tuning point");
            }
        }
    }
    if (at_state.phase==AT_HALTED && initial_phase!=AT_HALTED)
        ops_trial(at_state.point,0,at_state.reason);
    at_publish();
    if (at_state.phase == AT_HALTED) {
        sys->mining_paused = true;
        return false; // Existing pause path cuts power; no automatic recovery.
    }
    return true;
}

void POWER_MANAGEMENT_init_frequency(GlobalState * GLOBAL_STATE)
{
    float frequency = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);

    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.frequency_value = frequency;
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.actual_frequency = 50.0;
    GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate = expected_hashrate(GLOBAL_STATE);
    
    char expected_hashrate_str[16] = {0};
    suffixString(GLOBAL_STATE->POWER_MANAGEMENT_MODULE.expected_hashrate * 1e6, expected_hashrate_str, sizeof(expected_hashrate_str), 0);
    ESP_LOGI(TAG, "ASIC Frequency: %g MHz, Expected hashrate: %sH/s", frequency, expected_hashrate_str);
}

void POWER_MANAGEMENT_task(void * pvParameters)
{
    ESP_LOGI(TAG, "Starting");

    GlobalState * GLOBAL_STATE = (GlobalState *) pvParameters;

    PowerManagementModule * power_management = &GLOBAL_STATE->POWER_MANAGEMENT_MODULE;
    SystemModule * sys_module = &GLOBAL_STATE->SYSTEM_MODULE;

    POWER_MANAGEMENT_init_frequency(GLOBAL_STATE);
    
    float last_asic_frequency = power_management->frequency_value;

    vTaskDelay(500 / portTICK_PERIOD_MS);
    uint16_t last_core_voltage = 0.0;

    uint16_t last_known_asic_voltage = 0;
    float last_known_asic_frequency = 0.0;
    bool is_paused = false;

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
        ops_tick(GLOBAL_STATE);
        if (at_control(GLOBAL_STATE, is_paused)) {
            VCORE_check_fault(GLOBAL_STATE);
            vTaskDelay(POLL_RATE / portTICK_PERIOD_MS);
            continue;
        }
        if (at_state.phase == AT_HALTED && !is_paused) {
            mining_emergency_stop(GLOBAL_STATE);
            is_paused = true;
        }
        // User pause, hardware fault, or all pools unreachable
        bool wants_stop = at_state.phase == AT_HALTED || sys_module->mining_paused || sys_module->hardware_fault || sys_module->pools_unavailable;
        if (wants_stop && !is_paused) {
            mining_stop(GLOBAL_STATE);
            is_paused = true;
        } else if (!wants_stop && is_paused) {
            mining_start(GLOBAL_STATE);
            last_asic_frequency = power_management->frequency_value;
            last_core_voltage = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
            is_paused = false;
        }

        // If we've paused or have a hardware fault, skip doing anything else
        if (is_paused || sys_module->hardware_fault) {
            vTaskDelay(POLL_RATE / portTICK_PERIOD_MS);
            continue;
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

            last_known_asic_voltage = nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
            last_known_asic_frequency = nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);
            nvs_config_set_bool(NVS_CONFIG_AUTO_FAN_SPEED, false);
            nvs_config_set_u16(NVS_CONFIG_MANUAL_FAN_SPEED, 100);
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

            nvs_config_set_u16(NVS_CONFIG_ASIC_VOLTAGE, reduced_voltage);
            nvs_config_set_float(NVS_CONFIG_ASIC_FREQUENCY, reduced_asic_frequency);
            
            ESP_LOGI(TAG, "Restoring at reduced settings: %umV (was %umV), %.0f MHz (was %.0f MHz)",
                     reduced_voltage, last_known_asic_voltage, reduced_asic_frequency, last_known_asic_frequency);

            uint8_t chip_count = mining_start(GLOBAL_STATE);

            if (chip_count > 0) {
                // Frequency reduction will now be applied by normal power management loop
                nvs_config_set_bool(NVS_CONFIG_OVERHEAT_MODE, false);
                ESP_LOGI(TAG, "Resuming normal operation. Reduced frequency (%.0f MHz) will be applied automatically.", reduced_asic_frequency);
            }
        }

        uint16_t core_voltage = GLOBAL_STATE->SELF_TEST_MODULE.is_active
                                 ? GLOBAL_STATE->DEVICE_CONFIG.family.asic.default_voltage_mv
                                 : nvs_config_get_u16(NVS_CONFIG_ASIC_VOLTAGE);
        float asic_frequency = GLOBAL_STATE->SELF_TEST_MODULE.is_active
                                 ? GLOBAL_STATE-> DEVICE_CONFIG.family.asic.default_frequency_mhz
                                 : nvs_config_get_float(NVS_CONFIG_ASIC_FREQUENCY);

        if (!GLOBAL_STATE->SELF_TEST_MODULE.is_active && POWER_AUTOTUNE_supported(GLOBAL_STATE) && ops_quiet())
            asic_frequency=fminf(asic_frequency,450);
        if (core_voltage != last_core_voltage) {
            ESP_LOGI(TAG, "setting new vcore voltage to %umV", core_voltage);
            VCORE_set_voltage(GLOBAL_STATE, (double) core_voltage / 1000.0);
            last_core_voltage = core_voltage;
        }

        if (asic_frequency != last_asic_frequency) {
            ESP_LOGI(TAG, "New ASIC frequency requested: %g MHz (current: %g MHz)", asic_frequency, last_asic_frequency);
            
            power_management->frequency_value = asic_frequency;
            power_management->expected_hashrate = expected_hashrate(GLOBAL_STATE);

            ASIC_set_frequency(GLOBAL_STATE);
            ASIC_set_nonce_space(GLOBAL_STATE);
            difficulty_controller_update(GLOBAL_STATE);
            
            last_asic_frequency = asic_frequency;
        }

        // Check for changing of overheat mode
        bool new_overheat_mode = nvs_config_get_bool(NVS_CONFIG_OVERHEAT_MODE);
        
        if (new_overheat_mode != sys_module->overheat_mode) {
            sys_module->overheat_mode = new_overheat_mode;
            ESP_LOGI(TAG, "Overheat mode updated to: %d", sys_module->overheat_mode);
        }

        VCORE_check_fault(GLOBAL_STATE);

        // looper:
        vTaskDelay(POLL_RATE / portTICK_PERIOD_MS);
    }
}
