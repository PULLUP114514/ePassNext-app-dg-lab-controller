#ifndef DG_LAB_GATT_H
#define DG_LAB_GATT_H

#include "hci.h"

enum { GATT_VALUE_MAX = BLE_ATT_MTU - 3, GATT_QUEUE_SIZE = 8 };

/* One client per connected bearer. All three calls run on the same worker. */
typedef struct {
    ble_t *ble;
    uint16_t write_handle, notify_handle;
    bool write_command;
    uint8_t pending[GATT_QUEUE_SIZE][GATT_VALUE_MAX], lengths[GATT_QUEUE_SIZE];
    unsigned head, count;
} gatt_t;

/* Discover the V3 service and enable notifications, without sending device
 * commands. Cancellation applies only during discovery and subscription. */
int gatt_open(gatt_t *g, ble_t *b, bool (*cancel)(void));
/* Returns zero on success. A failed transaction requires disconnecting. */
int gatt_write(gatt_t *g, const uint8_t *data, size_t len);
/* data must hold GATT_VALUE_MAX bytes. Zero timeout polls without sleeping.
 * Returns the notification length, zero on timeout, or negative errno. */
int gatt_recv(gatt_t *g, uint8_t *data, int timeout_ms);

#endif
