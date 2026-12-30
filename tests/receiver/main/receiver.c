#include "protocol.h"

#include <inttypes.h>
#include <stdio.h>

#include "esp_err.h"
#include "esp_rom_serial_output.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define DEVICE_NAME "47L121000"

static ReceiverState state;
static uint16_t connection = BLE_HS_CONN_HANDLE_NONE;
static uint16_t notifyHandle;
static bool subscribed;
static uint8_t addressType;
static uint8_t address[6];
static int64_t lastB0;
static int64_t dropUntil;
static bool dropOnce;
static struct ble_npl_callout consoleTimer;

static int GapEvent(struct ble_gap_event *event, void *arg);

static void ResetSession(void)
{
    state = (ReceiverState){0};
    connection = BLE_HS_CONN_HANDLE_NONE;
    subscribed = false;
    dropUntil = 0;
    lastB0 = 0;
}

static void PrintStatus(void)
{
    printf("SIM name=%s MAC=%02X:%02X:%02X:%02X:%02X:%02X type=%u connected=%d "
           "subscribed=%d A=%u B=%u limit=%u,%u\n",
           DEVICE_NAME, address[5], address[4], address[3], address[2], address[1], address[0],
           addressType, connection != BLE_HS_CONN_HANDLE_NONE, subscribed,
           state.strength[0], state.strength[1], state.limit[0], state.limit[1]);
}

static void NotifyStrength(uint8_t sequence, int64_t now)
{
    uint8_t reply[] = {0xb1, sequence, state.strength[0], state.strength[1]};
    const char *status;
    int rc = 0;
    if (!subscribed) {
        status = "UNSUBSCRIBED";
    } else if (now < dropUntil) {
        status = "DROPPED";
        if (dropOnce) dropUntil = 0;
    } else {
        struct os_mbuf *packet = ble_hs_mbuf_from_flat(reply, sizeof(reply));
        rc = packet ? ble_gatts_notify_custom(connection, notifyHandle, packet) : BLE_HS_ENOMEM;
        status = rc ? "ERROR" : "TX";
    }
    printf("%s B1 %02X %02X %02X rc=%d\n", status, reply[1], reply[2], reply[3], rc);
}

static int Access(uint16_t conn, uint16_t handle, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_READ_NOT_PERMITTED;
    if (conn != connection || handle == notifyHandle) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;

    int64_t now = esp_timer_get_time();
    uint8_t data[20], sequence;
    uint16_t length;
    if (ble_hs_mbuf_to_flat(ctx->om, data, sizeof(data), &length) != 0 ||
        !ApplyCommand(&state, data, length, &sequence)) {
        printf("REJECT t_us=%" PRId64 " len=%u\n", now, OS_MBUF_PKTLEN(ctx->om));
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }

    char hex[3 * sizeof(data) + 1];
    for (int i = 0; i < length; ++i) {
        snprintf(hex + 3 * i, 4, " %02X", data[i]);
    }
    if (data[0] == 0xbf) {
        printf("RX%s t_us=%" PRId64 " limit=%u,%u A=%u B=%u\n",
               hex, now, state.limit[0], state.limit[1], state.strength[0], state.strength[1]);
    } else {
        printf("RX%s t_us=%" PRId64 " dt_us=%" PRId64 " seq=%u A=%u B=%u wave=%d,%d\n",
               hex, now, lastB0 ? now - lastB0 : 0, sequence, state.strength[0],
               state.strength[1], state.waveValid[0], state.waveValid[1]);
        lastB0 = now;
        if (sequence != 0) NotifyStrength(sequence, now);
    }
    return 0;
}

static const struct ble_gatt_svc_def services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180c),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = BLE_UUID16_DECLARE(0x150a),
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
                .access_cb = Access,
            }, {
                .uuid = BLE_UUID16_DECLARE(0x150b),
                .flags = BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &notifyHandle,
                .access_cb = Access,
            }, {0}
        },
    }, {0}
};

static void Advertise(void)
{
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .name = (uint8_t *)DEVICE_NAME,
        .name_len = sizeof(DEVICE_NAME) - 1,
        .name_is_complete = 1,
        .uuids16 = (ble_uuid16_t[]){BLE_UUID16_INIT(0x180c)},
        .num_uuids16 = 1,
        .uuids16_is_complete = 1,
    };
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = 80,  // 50 ms in units of 625 us
        .itvl_max = 96,
    };
    int rc = ble_gap_adv_set_fields(&fields);
    if (!rc) rc = ble_gap_adv_start(addressType, NULL, BLE_HS_FOREVER, &params, GapEvent, NULL);
    printf("ADV name=%s rc=%d\n", DEVICE_NAME, rc);
}

static int GapEvent(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        printf("CONNECT status=%d\n", event->connect.status);
        if (event->connect.status == 0) connection = event->connect.conn_handle;
        else Advertise();
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ResetSession();
        printf("DISCONNECT reason=%d A=0 B=0\n", event->disconnect.reason);
        Advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (connection == BLE_HS_CONN_HANDLE_NONE) Advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == notifyHandle) {
            subscribed = event->subscribe.cur_notify;
            printf("SUBSCRIBE 150B notify=%d\n", subscribed);
            if (subscribed) {
                // Some V3 units identify themselves before the first B1.
                uint8_t id[] = {0x53, 0, address[3], address[2], address[1], address[0]};
                struct os_mbuf *packet = ble_hs_mbuf_from_flat(id, sizeof(id));
                int rc = packet ? ble_gatts_notify_custom(connection, notifyHandle, packet) : BLE_HS_ENOMEM;
                printf("TX 53 00 rc=%d\n", rc);
            }
        }
        break;
    }
    return 0;
}

// Run fault injection on the host queue so no separate task can race a disconnect.
static void PollConsole(struct ble_npl_event *event)
{
    int64_t now = esp_timer_get_time();
    if (dropUntil && now >= dropUntil) {
        dropUntil = 0;
        printf("FAULT expired\n");
    }
    uint8_t ch;
    for (int i = 0; i < 8 && esp_rom_output_rx_one_char(&ch) == 0; ++i) {
        if (ch == '?') {
            PrintStatus();
        } else if (connection != BLE_HS_CONN_HANDLE_NONE) {
            if (ch == 'd' || ch == 'D') {
                dropOnce = ch == 'd';
                dropUntil = now + 5000000;
                printf("FAULT drop=%s timeout_ms=5000\n", dropOnce ? "next" : "all");
            } else if (ch == 'x') {
                int rc = ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
                printf("FAULT disconnect rc=%d\n", rc);
            } else if (ch == 'r') {
                dropUntil = 0;
                printf("FAULT cleared\n");
            }
        }
    }
    ESP_ERROR_CHECK(ble_npl_callout_reset(&consoleTimer, ble_npl_time_ms_to_ticks32(30)));
}

static void OnSync(void)
{
    ESP_ERROR_CHECK(ble_hs_util_ensure_addr(0));
    ESP_ERROR_CHECK(ble_hs_id_infer_auto(0, &addressType));
    ESP_ERROR_CHECK(ble_hs_id_copy_addr(addressType, address, NULL));
    PrintStatus();
    Advertise();
}

static void OnReset(int reason)
{
    ResetSession();
    printf("RESET reason=%d A=0 B=0\n", reason);
}

static void RunHost(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void app_main(void)
{
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = OnSync;
    ble_hs_cfg.reset_cb = OnReset;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set(DEVICE_NAME));
    ESP_ERROR_CHECK(ble_gatts_count_cfg(services));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(services));
    ESP_ERROR_CHECK(ble_npl_callout_init(&consoleTimer, nimble_port_get_dflt_eventq(),
                                         PollConsole, NULL));
    ESP_ERROR_CHECK(ble_npl_callout_reset(&consoleTimer, ble_npl_time_ms_to_ticks32(30)));
    nimble_port_freertos_init(RunHost);
}
