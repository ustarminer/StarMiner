/*************************************************************************
	> File Name: gatt_service.h
	> Author: vincent
	> Mail: vincent@vincent.mail 
	> Created Time: Wed Jan  7 11:31:54 2026
 ************************************************************************/


#ifndef GATT_SERVICE_H
#define GATT_SERVICE_H

#include <stdbool.h>

void gatt_service_init(void *pvParameters, bool s_ble_pair);
void gatt_service_deinit(void);
/* Starts the service again in the background. It reads its settings only when it starts, so this
 * is needed when the key for the app has changed. A phone that is connected has to connect again.
 * With `always` = false this happens only if the miner is open for a new phone and should not be,
 * or the other way round, and a phone that is connected can finish first. */
void gatt_service_restart(bool always);
#endif // GATT_SERVICE_H
