#include "pager_ble.h"

#include "pager_config.h"
#if RFCAT_ENABLE && BLE_ALLOW_RFCAT
#include "pager_rfcat.h"
#endif

#if BLE_ENABLE

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

void ble_store_config_init(void);

static const char *TAG = "pager_ble";

/* Nordic UART Service UUIDs (little-endian byte order for NimBLE). */
static const ble_uuid128_t uuid_service = BLE_UUID128_INIT(
    0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,
    0x93, 0xF3, 0xA3, 0xB5, 0x01, 0x00, 0x40, 0x6E);
static const ble_uuid128_t uuid_rx = BLE_UUID128_INIT(
    0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,
    0x93, 0xF3, 0xA3, 0xB5, 0x02, 0x00, 0x40, 0x6E);
static const ble_uuid128_t uuid_tx = BLE_UUID128_INIT(
    0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,
    0x93, 0xF3, 0xA3, 0xB5, 0x03, 0x00, 0x40, 0x6E);
/* Binary audio side-channels (same service, outside the NUS spec):
 *   ...0004 audio-in:  phone -> device, write-no-response ADPCM frames
 *   ...0005 audio-out: device -> phone, notify, RX audio bitstream */
static const ble_uuid128_t uuid_audio_in = BLE_UUID128_INIT(
    0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,
    0x93, 0xF3, 0xA3, 0xB5, 0x04, 0x00, 0x40, 0x6E);
static const ble_uuid128_t uuid_audio_out = BLE_UUID128_INIT(
    0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0,
    0x93, 0xF3, 0xA3, 0xB5, 0x05, 0x00, 0x40, 0x6E);

#if BLE_REQUIRE_PAIRING
#define RX_SEC_FLAGS (BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN)
#else
#define RX_SEC_FLAGS 0
#endif

static uint16_t tx_handle;
static uint16_t audio_out_handle;
static pager_ble_audio_sink_t audio_sink;
static uint16_t conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint8_t own_addr_type;
static volatile bool active;
static volatile bool subscribed;
static volatile uint32_t passkey;
static bool want_fast;           /* explicitly requested (audio stream/upload/RX) */
static bool auto_fast;           /* bulk traffic seen (file lists, logs, captures, uploads) */
static volatile uint32_t bulk_bytes;
static int64_t bulk_window_us, bulk_last_us;
#define BULK_WINDOW_US   500000   /* measure traffic over 0.5 s */
#define BULK_BYTES       1500U    /* >= 3 KB/s either way => go fast */
#define BULK_IDLE_US     3000000  /* relax 3 s after the burst ends */
static uint16_t link_itvl;          /* units of 1.25 ms */
static uint8_t link_phy = 1;
static char link_info[48];

static void apply_link_params(void)
{
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE) return;
    struct ble_gap_upd_params p = {
        .itvl_min = (want_fast || auto_fast) ? 6 : 24,    /* 7.5 / 30 ms */
        .itvl_max = (want_fast || auto_fast) ? 12 : 40,   /* 15  / 50 ms */
        .latency = 0,
        .supervision_timeout = 400,              /* 4 s */
        .min_ce_len = 0, .max_ce_len = 0,
    };
    int rc = ble_gap_update_params(conn_handle, &p);
    if (rc != 0 && rc != BLE_HS_EALREADY)
        ESP_LOGW(TAG, "conn param update rc=%d", rc);
    if (want_fast || auto_fast) {
        ble_gap_set_prefered_le_phy(conn_handle, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_2M_MASK,
                                    BLE_GAP_LE_PHY_CODED_ANY);
        ble_gap_set_data_len(conn_handle, 251, 2120);
    }
}
static char dev_name[BLE_NAME_MAX + 1];
static uint32_t pin_setting = BLE_FIXED_PASSKEY;

static void default_name(char *out, size_t n)
{
    uint8_t mac[6] = {0};
    if (BLE_NAME_MAC_SUFFIX && esp_read_mac(mac, ESP_MAC_BT) == ESP_OK)
        snprintf(out, n, "%s %02X%02X", BLE_DEVICE_NAME, mac[4], mac[5]);
    else
        snprintf(out, n, "%s", BLE_DEVICE_NAME);
}
static QueueHandle_t cmd_queue;
static SemaphoreHandle_t host_stopped;
static bool stack_initialized;

typedef struct {
    char line[BLE_CMD_MAX_LEN];
} cmd_t;

static void advertise(void);

static int rx_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt,
                     void *arg)
{
    (void)conn; (void)attr; (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
        return BLE_ATT_ERR_UNLIKELY;

    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len == 0)
        return 0;
    cmd_t cmd = {0};
    if (len >= sizeof(cmd.line))
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (ble_hs_mbuf_to_flat(ctxt->om, cmd.line, sizeof(cmd.line) - 1U, &len) != 0)
        return BLE_ATT_ERR_UNLIKELY;
    cmd.line[len] = '\0';
    bulk_bytes += len;
    /* Drop the queue entry rather than blocking the host task when the main loop is busy. */
    if (xQueueSend(cmd_queue, &cmd, 0) != pdTRUE)
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    return 0;
}

static int audio_in_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt,
                           void *arg)
{
    (void)conn; (void)attr; (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
        return BLE_ATT_ERR_UNLIKELY;
    uint8_t buf[256];
    uint16_t len = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len) != 0)
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    bulk_bytes += len;
    pager_ble_audio_sink_t sink = audio_sink;
    if (sink && len)
        sink(buf, len);          /* runs on the NimBLE host task: keep it short */
    return 0;
}

static int tx_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt,
                     void *arg)
{
    (void)conn; (void)attr; (void)ctxt; (void)arg;
    return 0; /* notify-only; reads return an empty value */
}

static const struct ble_gatt_svc_def gatt_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &uuid_service.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &uuid_rx.u,
                .access_cb = rx_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | RX_SEC_FLAGS,
            },
            {
                .uuid = &uuid_tx.u,
                .access_cb = tx_access,
                .val_handle = &tx_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            },
            {
                .uuid = &uuid_audio_in.u,
                .access_cb = audio_in_access,
                .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | RX_SEC_FLAGS,
            },
            {
                .uuid = &uuid_audio_out.u,
                .access_cb = tx_access,
                .val_handle = &audio_out_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY,
            },
            {0},
        },
    },
    {0},
};

static bool link_authorized(void)
{
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE)
        return false;
#if BLE_REQUIRE_PAIRING
    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find(conn_handle, &desc) != 0)
        return false;
    return desc.sec_state.encrypted && desc.sec_state.authenticated;
#else
    return true;
#endif
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            conn_handle = event->connect.conn_handle;
            ESP_LOGI(TAG, "connected");
            {
                struct ble_gap_conn_desc d;
                if (ble_gap_conn_find(conn_handle, &d) == 0) link_itvl = d.conn_itvl;
            }
            link_phy = 1;
            if (want_fast) apply_link_params();
#if BLE_REQUIRE_PAIRING
            ble_gap_security_initiate(conn_handle); /* ask the phone to pair at once */
#endif
        } else {
            advertise();
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected (reason %d)", event->disconnect.reason);
        conn_handle = BLE_HS_CONN_HANDLE_NONE;
        subscribed = false;
        passkey = 0;
        if (active)
            advertise();
        return 0;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (active)
            advertise();
        return 0;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == tx_handle)
            subscribed = event->subscribe.cur_notify;
        return 0;
    case BLE_GAP_EVENT_ENC_CHANGE:
        passkey = 0;
        ESP_LOGI(TAG, "link security update, status=%d", event->enc_change.status);
        /* Don't hang up on a failed encryption. The usual cause is a stale
         * bond: the phone kept keys this pager lost (reflash / NVS erase).
         * Terminating made the phone retry the same dead key forever ("needs
         * a reset"). Staying connected lets the phone's next protected GATT
         * access trigger a fresh pairing; the attributes still require an
         * authenticated link, and the app gives up and re-pairs if not. */
        if (event->enc_change.status != 0) {
            struct ble_gap_conn_desc d;
            if (ble_gap_conn_find(event->enc_change.conn_handle, &d) == 0)
                ble_store_util_delete_peer(&d.peer_id_addr);   /* drop any half record */
            ESP_LOGW(TAG, "encryption failed (stale bond on the phone?): waiting for re-pairing");
        }
        return 0;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0)
            ble_store_util_delete_peer(&desc.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_CONN_UPDATE: {
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(event->conn_update.conn_handle, &d) == 0) {
            link_itvl = d.conn_itvl;
            ESP_LOGI(TAG, "link interval %u.%02u ms latency %u (status %d)",
                     (unsigned)(d.conn_itvl * 125U / 100U), (unsigned)(d.conn_itvl * 125U % 100U),
                     (unsigned)d.conn_latency, event->conn_update.status);
        }
        return 0;
    }
    case BLE_GAP_EVENT_PHY_UPDATE_COMPLETE:
        if (event->phy_updated.status == 0) link_phy = event->phy_updated.tx_phy;
        ESP_LOGI(TAG, "PHY %s (status %d)", link_phy == BLE_GAP_LE_PHY_2M ? "2M" :
                 link_phy == BLE_GAP_LE_PHY_CODED ? "CODED" : "1M", event->phy_updated.status);
        return 0;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (event->passkey.params.action == BLE_SM_IOACT_DISP) {
            uint32_t pin = pin_setting ? pin_setting : (esp_random() % 1000000U);
            if (pin == 0)
                pin = 1;
            struct ble_sm_io io = {.action = BLE_SM_IOACT_DISP, .passkey = pin};
            passkey = pin;
            /* Display-less units: the PIN is also on the USB console. */
            ESP_LOGW(TAG, "==== BLE PAIRING PIN: %06lu (%s) ====", (unsigned long)pin,
                     pin_setting ? "fixed" : "random");
            ble_sm_inject_io(event->passkey.conn_handle, &io);
        }
        return 0;
    default:
        return 0;
    }
}

static void advertise(void)
{
    /* Stop any stale advertising before reconfiguring. */
    ble_gap_adv_stop();

    struct ble_hs_adv_fields fields = {0};
    /* The service UUID goes in the PRIMARY advertisement (flags 3 + UUID 18 bytes)
     * and the name in the scan response. The phone app scans with a service-UUID
     * filter; with the UUID only in the scan response, Android's (often hardware)
     * filter only matched when the scan-response packet happened to be received,
     * so the pager was intermittently "not found". */
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = (ble_uuid128_t *)&uuid_service;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    if (ble_gap_adv_set_fields(&fields) != 0) {
        ESP_LOGE(TAG, "could not set advertising data");
        return;
    }
    struct ble_hs_adv_fields rsp = {0};
    rsp.name = (const uint8_t *)ble_svc_gap_device_name();
    rsp.name_len = strlen(ble_svc_gap_device_name());
    rsp.name_is_complete = 1;
    if (ble_gap_adv_rsp_set_fields(&rsp) != 0)
        ESP_LOGW(TAG, "scan-response set failed; name may be missing");

    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = BLE_GAP_ADV_ITVL_MS(BLE_ADV_INTERVAL_MS),
        .itvl_max = BLE_GAP_ADV_ITVL_MS(BLE_ADV_INTERVAL_MS),
    };
    int rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &params,
                               gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY)
        ESP_LOGE(TAG, "advertising failed, rc=%d", rc);
}

static void on_sync(void)
{
    if (ble_hs_util_ensure_addr(0) != 0 ||
        ble_hs_id_infer_auto(0, &own_addr_type) != 0) {
        ESP_LOGE(TAG, "no usable BLE address");
        return;
    }
    if (active)
        advertise();
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();   /* returns after nimble_port_stop() */
    nimble_port_freertos_deinit();
    xSemaphoreGive(host_stopped);
}

bool pager_ble_supported(void) { return true; }
bool pager_ble_active(void) { return active; }
bool pager_ble_connected(void) { return conn_handle != BLE_HS_CONN_HANDLE_NONE; }
bool pager_ble_authorized(void) { return link_authorized(); }
uint32_t pager_ble_passkey(void) { return passkey; }

void pager_ble_set_fast(bool fast)
{
    if (fast == want_fast) return;
    want_fast = fast;
    if (!auto_fast) apply_link_params();
}

const char *pager_ble_link_info(void)
{
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE) return "NO LINK";
    snprintf(link_info, sizeof(link_info), "ITVL %u.%02uMS PHY %s MTU %u%s",
             (unsigned)(link_itvl * 125U / 100U), (unsigned)(link_itvl * 125U % 100U),
             link_phy == 2 ? "2M" : link_phy == 3 ? "CODED" : "1M",
             (unsigned)pager_ble_mtu(), want_fast ? " FAST" : auto_fast ? " FAST(AUTO)" : "");
    return link_info;
}

void pager_ble_set_name(const char *name)
{
    if (name && *name) snprintf(dev_name, sizeof(dev_name), "%s", name);
    else default_name(dev_name, sizeof(dev_name));
    if (!active) return;
    ble_svc_gap_device_name_set(dev_name);
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE)
        advertise();               /* refresh the scan response now */
}

const char *pager_ble_name(void)
{
    if (!dev_name[0]) default_name(dev_name, sizeof(dev_name));
    return dev_name;
}

void pager_ble_set_pin(uint32_t pin) { pin_setting = pin > 999999U ? 0 : pin; }
uint32_t pager_ble_pin_setting(void) { return pin_setting; }

esp_err_t pager_ble_start(void)
{
    if (active)
        return ESP_OK;
    if (!cmd_queue) {
        cmd_queue = xQueueCreate(BLE_CMD_QUEUE_DEPTH, sizeof(cmd_t));
        host_stopped = xSemaphoreCreateBinary();
        if (!cmd_queue || !host_stopped)
            return ESP_ERR_NO_MEM;
    }
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK)
        return err;
    stack_initialized = true;

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_mitm = BLE_REQUIRE_PAIRING;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_bonding = BLE_BONDING;
    if (BLE_BONDING) {
        /* ENC: LTK so we can re-encrypt without re-pairing.
         * ID:  IRK so we can resolve the phone's random resolvable address
         *      after a reconnect — without this the phone looks like a new
         *      device every reboot and forces a fresh pairing. */
        ble_hs_cfg.sm_our_key_dist |= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
        ble_hs_cfg.sm_their_key_dist |= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    }

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(gatt_services);
    if (rc == 0)
        rc = ble_gatts_add_svcs(gatt_services);
    if (rc != 0) {
        ESP_LOGE(TAG, "GATT setup failed, rc=%d", rc);
        nimble_port_deinit();
        stack_initialized = false;
        return ESP_FAIL;
    }
    if (!dev_name[0]) default_name(dev_name, sizeof(dev_name));
    ble_svc_gap_device_name_set(dev_name);
    ble_att_set_preferred_mtu(BLE_PREFERRED_MTU);
    ble_store_config_init();

    active = true;
    nimble_port_freertos_init(host_task);
    ESP_LOGI(TAG, "BLE started as \"%s\" (PIN %s)", dev_name,
             pin_setting ? "fixed" : "random, printed here when pairing");
    return ESP_OK;
}

void pager_ble_stop(void)
{
    if (!active)
        return;
    active = false;
    subscribed = false;
    passkey = 0;
    ble_gap_adv_stop();
    if (conn_handle != BLE_HS_CONN_HANDLE_NONE)
        ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    if (nimble_port_stop() == 0) {
        xSemaphoreTake(host_stopped, pdMS_TO_TICKS(2000));
        nimble_port_deinit();
    }
    stack_initialized = false;
    conn_handle = BLE_HS_CONN_HANDLE_NONE;
    if (cmd_queue)
        xQueueReset(cmd_queue);
    ESP_LOGI(TAG, "BLE stopped");
}

/* Any bulk transfer (file listing/download, RF log dumps, captures, raw
 * streams, uploads) flips the link into fast mode by itself, and back to
 * relaxed once it has been quiet for 3 s. */
static void bulk_tick(void)
{
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE) { auto_fast = false; bulk_bytes = 0; return; }
    int64_t now = esp_timer_get_time();
    if (now - bulk_window_us < BULK_WINDOW_US) return;
    uint32_t n = bulk_bytes;
    bulk_bytes = 0;
    bulk_window_us = now;
    if (n >= BULK_BYTES) {
        bulk_last_us = now;
        if (!auto_fast) { auto_fast = true; if (!want_fast) apply_link_params(); }
    } else if (auto_fast && now - bulk_last_us > BULK_IDLE_US) {
        auto_fast = false;
        if (!want_fast) apply_link_params();
    }
}

bool pager_ble_next_command(char *out, size_t out_len)
{
    bulk_tick();
    /* Watchdog: restart advertising if it has been off for a while with no
     * connection. It must be debounced: the instant a phone connects, the
     * controller stops advertising a few ms before the CONNECT event reaches
     * gap_event(), and restarting advertising inside that window (this runs
     * every main-loop pass) disrupted the connection setup -- that was the
     * "hit or miss" connecting and the burst of 'advertising failed' lines. */
    static TickType_t adv_idle_since;
    if (active && conn_handle == BLE_HS_CONN_HANDLE_NONE && !ble_gap_adv_active()) {
        TickType_t now = xTaskGetTickCount();
        if (!adv_idle_since)
            adv_idle_since = now ? now : 1;
        else if ((TickType_t)(now - adv_idle_since) >= pdMS_TO_TICKS(2500)) {
            adv_idle_since = 0;
            advertise();
        }
    } else {
        adv_idle_since = 0;
    }

    cmd_t cmd;
    if (!cmd_queue || xQueueReceive(cmd_queue, &cmd, 0) != pdTRUE)
        return false;
    strlcpy(out, cmd.line, out_len);
    return true;
}

void pager_ble_send(const char *text)
{
    /* Mirror every reply to the USB console as "< line" so the serial console
     * is two-way (and replies are visible in idf.py monitor even when no phone
     * is subscribed). Skipped while the binary rfcat bridge owns the link. */
#if RFCAT_ENABLE && BLE_ALLOW_RFCAT
    if (text && !pager_rfcat_active() && strncmp(text, "AUDIO FILL ", 11))
#else
    if (text && strncmp(text, "AUDIO FILL ", 11))   /* 4/s pacing chatter: BLE only */
#endif
    {
        for (const char *l = text; *l;) {
            const char *nl = strchr(l, '\n');
            int n = nl ? (int)(nl - l) : (int)strlen(l);
            if (n > 0) printf("< %.*s\n", n, l);
            l += n + (nl ? 1 : 0);
        }
    }
    if (!active || !subscribed || !text || !link_authorized())
        return;
    size_t len = strlen(text);
    bulk_bytes += (uint32_t)len;
    uint16_t chunk = ble_att_mtu(conn_handle);
    chunk = chunk > 3U ? chunk - 3U : 20U;
    for (size_t off = 0; off < len;) {
        size_t n = len - off < chunk ? len - off : chunk;
        int rc = BLE_HS_ENOMEM;
        for (int attempt = 0; attempt < 20 && rc == BLE_HS_ENOMEM; attempt++) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(text + off, n);
            if (!om)
                return;
            rc = ble_gatts_notify_custom(conn_handle, tx_handle, om);
            if (rc == BLE_HS_ENOMEM)
                vTaskDelay(pdMS_TO_TICKS(10)); /* wait for the controller to drain */
        }
        if (rc != 0)
            return;
        off += n;
    }
}

void pager_ble_set_audio_sink(pager_ble_audio_sink_t sink)
{
    audio_sink = sink;
}

bool pager_ble_send_audio(const uint8_t *data, size_t len)
{
    if (!active || !link_authorized() || !data || !len)
        return false;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    if (!om)
        return false;
    /* ENOMEM = controller backlog: drop the frame, audio must not block. */
    bulk_bytes += (uint32_t)len;
    return ble_gatts_notify_custom(conn_handle, audio_out_handle, om) == 0;
}

uint16_t pager_ble_mtu(void)
{
    return conn_handle == BLE_HS_CONN_HANDLE_NONE ? 23U : ble_att_mtu(conn_handle);
}

void pager_ble_printf(const char *fmt, ...)
{
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    pager_ble_send(buf);
}

#else /* !BLE_ENABLE */

bool pager_ble_supported(void) { return false; }
esp_err_t pager_ble_start(void) { return ESP_ERR_NOT_SUPPORTED; }
void pager_ble_stop(void) {}
bool pager_ble_active(void) { return false; }
bool pager_ble_authorized(void) { return false; }
bool pager_ble_connected(void) { return false; }
uint32_t pager_ble_passkey(void) { return 0; }
void pager_ble_set_name(const char *name) { (void)name; }
const char *pager_ble_name(void) { return BLE_DEVICE_NAME; }
void pager_ble_set_pin(uint32_t pin) { (void)pin; }
uint32_t pager_ble_pin_setting(void) { return 0; }
void pager_ble_set_fast(bool fast) { (void)fast; }
const char *pager_ble_link_info(void) { return "NO BLE"; }
bool pager_ble_next_command(char *out, size_t out_len) { (void)out; (void)out_len; return false; }
void pager_ble_send(const char *text) { (void)text; }
void pager_ble_printf(const char *fmt, ...) { (void)fmt; }
void pager_ble_set_audio_sink(pager_ble_audio_sink_t sink) { (void)sink; }
bool pager_ble_send_audio(const uint8_t *data, size_t len) { (void)data; (void)len; return false; }
uint16_t pager_ble_mtu(void) { return 23U; }

#endif
