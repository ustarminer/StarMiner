#ifndef POWER_MANAGEMENT_TASK_H_
#define POWER_MANAGEMENT_TASK_H_

#include "autotune.h"

typedef struct GlobalState GlobalState;

bool POWER_AUTOTUNE_supported(const GlobalState *g);
bool POWER_AUTOTUNE_request(AtProfile profile);
AtState POWER_AUTOTUNE_status(void);
bool POWER_AUTOTUNE_busy(void);

typedef struct
{
    float fan_perc;
    uint16_t fan_rpm;
    uint16_t fan2_rpm;
    float chip_temp_avg;
    float chip_temp2_avg;
    float vr_temp;
    float voltage;
    float frequency_value;
    float actual_frequency;    
    float expected_hashrate;
    float power;
    float current;
    float core_voltage;
} PowerManagementModule;

void POWER_MANAGEMENT_init_frequency(GlobalState * GLOBAL_STATE);

void POWER_MANAGEMENT_task(void * pvParameters);

#endif
