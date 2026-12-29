/*
 * Registration / provisioning mode (handoff §4.2).
 * Entered when the reed switch / button is held at power-up. The tag becomes connectable
 * for CONFIG_TAG_REG_WINDOW_S seconds, accepts tag ID, 128-bit key, interval and TX power,
 * then restarts into beacon mode. Writes require an LE Secure Connections link
 * authenticated with the static passkey CONFIG_TAG_PROV_PASSKEY (when MITM is enabled).
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "esp_app_desc.h"
#include "driver/gpio.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "sdkconfig.h"
#include "prov.h"

void ble_store_config_init(void);

#define SKIP_MAGIC 0x50524F56u   /* "PROV" */
static RTC_NOINIT_ATTR uint32_t s_skip_magic;

enum { CHR_TAG_ID = 2, CHR_KEY, CHR_INTERVAL, CHR_TXPWR, CHR_INFO, CHR_COMMIT };

#define PROV_UUID(n) BLE_UUID128_INIT(0xab, 0x54, 0x47, 0x41, 0x54, 0x55, 0x10, 0x9a, \
                                      0x3e, 0x4d, 0x2c, 0x7f, (n), 0x00, 0x8b, 0x6a)
static const ble_uuid128_t s_svc_uuid      = PROV_UUID(1);
static const ble_uuid128_t s_chr_tag_id    = PROV_UUID(CHR_TAG_ID);
static const ble_uuid128_t s_chr_key       = PROV_UUID(CHR_KEY);
static const ble_uuid128_t s_chr_interval  = PROV_UUID(CHR_INTERVAL);
static const ble_uuid128_t s_chr_txpwr     = PROV_UUID(CHR_TXPWR);
static const ble_uuid128_t s_chr_info      = PROV_UUID(CHR_INFO);
static const ble_uuid128_t s_chr_commit    = PROV_UUID(CHR_COMMIT);

#if CONFIG_TAG_PROV_REQUIRE_MITM
#define WR_FLAGS (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN)
#else
#define WR_FLAGS (BLE_GATT_CHR_F_WRITE)
#endif

static tag_cfg_t s_cfg;              /* working copy, saved on commit */
static bool s_key_written;
static uint32_t s_counter;
static uint16_t s_batt_mv;
static volatile bool s_commit;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint8_t s_own_addr_type;

static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg);
static int gap_event(struct ble_gap_event *ev, void *arg);

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = &s_chr_tag_id.u,   .access_cb = chr_access, .arg = (void *)CHR_TAG_ID,
              .flags = BLE_GATT_CHR_F_READ | WR_FLAGS },
            { .uuid = &s_chr_key.u,      .access_cb = chr_access, .arg = (void *)CHR_KEY,
              .flags = WR_FLAGS },
            { .uuid = &s_chr_interval.u, .access_cb = chr_access, .arg = (void *)CHR_INTERVAL,
              .flags = BLE_GATT_CHR_F_READ | WR_FLAGS },
            { .uuid = &s_chr_txpwr.u,    .access_cb = chr_access, .arg = (void *)CHR_TXPWR,
              .flags = BLE_GATT_CHR_F_READ | WR_FLAGS },
            { .uuid = &s_chr_info.u,     .access_cb = chr_access, .arg = (void *)CHR_INFO,
              .flags = BLE_GATT_CHR_F_READ },
            { .uuid = &s_chr_commit.u,   .access_cb = chr_access, .arg = (void *)CHR_COMMIT,
              .flags = WR_FLAGS },
            { 0 },
        },
    },
    { 0 },
};

bool prov_consume_skip_flag(void)
{
    bool skip = (s_skip_magic == SKIP_MAGIC);
    s_skip_magic = 0;
    return skip;
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    int id = (int)(intptr_t)arg;
    uint8_t buf[24];
    uint16_t len = 0;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        int rc = 0;
        switch (id) {
        case CHR_TAG_ID: {
            uint8_t v[4] = { s_cfg.tag_id & 0xFF, (s_cfg.tag_id >> 8) & 0xFF,
                             (s_cfg.tag_id >> 16) & 0xFF, s_cfg.tag_id >> 24 };
            rc = os_mbuf_append(ctxt->om, v, sizeof(v));
            break;
        }
        case CHR_INTERVAL: {
            uint8_t v[2] = { s_cfg.interval_s & 0xFF, s_cfg.interval_s >> 8 };
            rc = os_mbuf_append(ctxt->om, v, sizeof(v));
            break;
        }
        case CHR_TXPWR:
            rc = os_mbuf_append(ctxt->om, &s_cfg.tx_power_dbm, 1);
            break;
        case CHR_INFO: {
            char info[160];
            int n = snprintf(info, sizeof(info),
                             "{\"fw\":\"%s\",\"id\":\"%08lx\",\"ctr\":%lu,\"bat_mv\":%u,"
                             "\"prov\":%d,\"interval\":%u,\"txpwr\":%d}",
                             esp_app_get_description()->version, (unsigned long)s_cfg.tag_id,
                             (unsigned long)s_counter, s_batt_mv, s_cfg.provisioned,
                             s_cfg.interval_s, s_cfg.tx_power_dbm);
            rc = os_mbuf_append(ctxt->om, info, n);
            break;
        }
        default:
            return BLE_ATT_ERR_READ_NOT_PERMITTED;
        }
        return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (OS_MBUF_PKTLEN(ctxt->om) > sizeof(buf)) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    switch (id) {
    case CHR_TAG_ID:
        if (len != 4) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        {
            uint32_t v = get_le32(buf);
            if (v == 0 || v == 0xFFFFFFFFu) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
            s_cfg.tag_id = v;
        }
        return 0;
    case CHR_KEY:
        if (len != TAG_KEY_LEN) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        memcpy(s_cfg.key, buf, TAG_KEY_LEN);
        s_key_written = true;
        return 0;
    case CHR_INTERVAL:
        if (len != 2) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        {
            uint16_t v = (uint16_t)(buf[0] | (buf[1] << 8));
            if (v < CONFIG_TAG_MIN_INTERVAL_S || v > CONFIG_TAG_MAX_INTERVAL_S) {
                return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
            }
            s_cfg.interval_s = v;
        }
        return 0;
    case CHR_TXPWR:
        if (len != 1) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        if ((int8_t)buf[0] < -24 || (int8_t)buf[0] > 20) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        s_cfg.tx_power_dbm = (int8_t)buf[0];
        return 0;
    case CHR_COMMIT:
        if (len != 1 || buf[0] != 0xA5) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        s_commit = true;
        return 0;
    default:
        return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    }
}

static void put_adv_data(void)
{
    /* Advertising data: flags (LE general discoverable) + 128-bit service UUID */
    uint8_t adv[3 + 18];
    adv[0] = 0x02; adv[1] = 0x01; adv[2] = 0x06;
    adv[3] = 17;   adv[4] = 0x07;   /* complete list of 128-bit UUIDs */
    memcpy(&adv[5], s_svc_uuid.value, 16);

    /* Scan response: complete local name */
    char name[16];
    snprintf(name, sizeof(name), "UTAG-%08lX", (unsigned long)s_cfg.tag_id);
    uint8_t rsp[2 + sizeof(name)];
    size_t nlen = strlen(name);
    rsp[0] = (uint8_t)(nlen + 1);
    rsp[1] = 0x09;
    memcpy(&rsp[2], name, nlen);

    struct os_mbuf *m = os_msys_get_pkthdr(sizeof(adv), 0);
    if (m) {
        os_mbuf_append(m, adv, sizeof(adv));
        ble_gap_ext_adv_set_data(0, m);
    }
    m = os_msys_get_pkthdr(nlen + 2, 0);
    if (m) {
        os_mbuf_append(m, rsp, nlen + 2);
        ble_gap_ext_adv_rsp_set_data(0, m);
    }
}

static void start_adv(void)
{
    /* BLE_HS_EALREADY (already advertising) is harmless */
    (void)ble_gap_ext_adv_start(0, 0, 0);
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);

    struct ble_gap_ext_adv_params p;
    memset(&p, 0, sizeof(p));
    p.connectable = 1;
    p.scannable = 1;
    p.legacy_pdu = 1;
    p.itvl_min = 160;          /* 100 ms */
    p.itvl_max = 240;          /* 150 ms */
    p.channel_map = 0x07;
    p.own_addr_type = s_own_addr_type;
    p.primary_phy = BLE_HCI_LE_PHY_1M;
    p.secondary_phy = BLE_HCI_LE_PHY_1M;
    p.tx_power = 0;
    p.sid = 0;
    if (ble_gap_ext_adv_configure(0, &p, NULL, gap_event, NULL) != 0) {
        return;
    }
    put_adv_data();
    start_adv();
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
#if CONFIG_TAG_PROV_REQUIRE_MITM
            ble_gap_security_initiate(s_conn);   /* peripheral security request */
#endif
        } else {
            start_adv();
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        start_adv();
        return 0;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) start_adv();
        return 0;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (ev->passkey.params.action == BLE_SM_IOACT_DISP) {
            struct ble_sm_io io = { .action = BLE_SM_IOACT_DISP,
                                    .passkey = CONFIG_TAG_PROV_PASSKEY };
            ble_sm_inject_io(ev->passkey.conn_handle, &io);
        }
        return 0;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &desc) == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    default:
        return 0;
    }
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void restart_to_beacon(void)
{
    s_skip_magic = SKIP_MAGIC;
    esp_restart();
}

void prov_mode_run(const tag_cfg_t *cfg, uint32_t counter, uint16_t batt_mv)
{
    s_cfg = *cfg;
    s_counter = counter;
    s_batt_mv = batt_mv;

    if (nimble_port_init() != ESP_OK) {
        restart_to_beacon();
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_mitm = CONFIG_TAG_PROV_REQUIRE_MITM ? 1 : 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = 0;
    ble_hs_cfg.sm_their_key_dist = 0;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(s_svcs) != 0 || ble_gatts_add_svcs(s_svcs) != 0) {
        restart_to_beacon();
    }
    char name[16];
    snprintf(name, sizeof(name), "UTAG-%08lX", (unsigned long)s_cfg.tag_id);
    ble_svc_gap_device_name_set(name);
    ble_store_config_init();
    nimble_port_freertos_init(host_task);

#if CONFIG_TAG_LED_GPIO >= 0
    gpio_reset_pin(CONFIG_TAG_LED_GPIO);
    gpio_set_direction(CONFIG_TAG_LED_GPIO, GPIO_MODE_OUTPUT);
#endif
    TickType_t start = xTaskGetTickCount();
    const TickType_t window = pdMS_TO_TICKS(CONFIG_TAG_REG_WINDOW_S * 1000);
    const TickType_t max_window = window * 2;   /* extend while a phone/PC is connected */
    int led = 0;

    while (!s_commit) {
        TickType_t elapsed = xTaskGetTickCount() - start;
        bool connected = (s_conn != BLE_HS_CONN_HANDLE_NONE);
        if ((elapsed > window && !connected) || elapsed > max_window) {
            break;
        }
#if CONFIG_TAG_LED_GPIO >= 0
        led ^= 1;
        gpio_set_level(CONFIG_TAG_LED_GPIO, led);
#else
        (void)led;
#endif
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    if (s_commit) {
        if (s_key_written) {
            s_cfg.provisioned = 1;
        }
        tag_cfg_save(&s_cfg);
        vTaskDelay(pdMS_TO_TICKS(500));    /* let the write response go out */
        if (s_conn != BLE_HS_CONN_HANDLE_NONE) {
            ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
#if CONFIG_TAG_LED_GPIO >= 0
    gpio_set_level(CONFIG_TAG_LED_GPIO, 0);
#endif
    restart_to_beacon();
}
