/*
 * Registration / provisioning mode (handoff §4.2), NimBLE-Arduino GATT server.
 * Entered when the reed switch / button is held at power-up. The tag becomes connectable
 * for TAG_REG_WINDOW_S seconds as "UTAG-xxxxxxxx", accepts tag ID, 128-bit key, interval and
 * TX power, then restarts into beacon mode. Writes require an LE Secure Connections link
 * authenticated with the static passkey TAG_PROV_PASSKEY (when TAG_PROV_REQUIRE_MITM = 1).
 *
 * GATT service UUID base 6a8b000N-7f2c-4d3e-9a10-5554414754ab (same as the ESP-IDF build,
 * works unchanged with server/tools/provision_tag.py):
 *   N=1 service
 *   N=2 tag ID      (R/W, uint32 LE)
 *   N=3 key         (W,   16 bytes)
 *   N=4 interval    (R/W, uint16 LE seconds, TAG_MIN..TAG_MAX_INTERVAL_S)
 *   N=5 TX power    (R/W, int8 dBm, -24..20)
 *   N=6 info        (R,   JSON text)
 *   N=7 commit      (W,   1 byte 0xA5 -> save and restart in beacon mode)
 *
 * Difference to the ESP-IDF build: NimBLE-Arduino cannot return an ATT error from onWrite,
 * so an invalid value is ignored, reported as "err" in the info JSON, and blocks the commit.
 */
#include <Arduino.h>
#include <string.h>
#include "esp_system.h"
#include "esp_attr.h"
#include "tag_config.h"
#include "tag_ble.h"

#define SKIP_MAGIC 0x50524F56u           /* "PROV" */
static RTC_NOINIT_ATTR uint32_t s_skip_magic;

#define UUID_SVC      "6a8b0001-7f2c-4d3e-9a10-5554414754ab"
#define UUID_TAG_ID   "6a8b0002-7f2c-4d3e-9a10-5554414754ab"
#define UUID_KEY      "6a8b0003-7f2c-4d3e-9a10-5554414754ab"
#define UUID_INTERVAL "6a8b0004-7f2c-4d3e-9a10-5554414754ab"
#define UUID_TXPWR    "6a8b0005-7f2c-4d3e-9a10-5554414754ab"
#define UUID_INFO     "6a8b0006-7f2c-4d3e-9a10-5554414754ab"
#define UUID_COMMIT   "6a8b0007-7f2c-4d3e-9a10-5554414754ab"

/* 128-bit service UUID, little-endian, for the raw advertising data */
static const uint8_t SVC_UUID_LE[16] = {0xab, 0x54, 0x47, 0x41, 0x54, 0x55, 0x10, 0x9a,
                                        0x3e, 0x4d, 0x2c, 0x7f, 0x01, 0x00, 0x8b, 0x6a};

#if TAG_PROV_REQUIRE_MITM
#define WR_PROPS (NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::WRITE_AUTHEN)
#else
#define WR_PROPS (NIMBLE_PROPERTY::WRITE)
#endif

enum { CHR_TAG_ID = 2, CHR_KEY, CHR_INTERVAL, CHR_TXPWR, CHR_INFO, CHR_COMMIT };

static tag_cfg_t s_cfg;                  /* working copy, saved on commit */
static bool s_key_written;
static bool s_bad_write;
static uint32_t s_counter;
static uint16_t s_batt_mv;
static volatile bool s_commit;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static NimBLECharacteristic *s_chr_info;
static NimBLECharacteristic *s_chr_tag_id;
static NimBLECharacteristic *s_chr_interval;
static NimBLECharacteristic *s_chr_txpwr;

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

static void refresh_values(void)
{
    uint8_t id[4] = {(uint8_t)(s_cfg.tag_id), (uint8_t)(s_cfg.tag_id >> 8),
                     (uint8_t)(s_cfg.tag_id >> 16), (uint8_t)(s_cfg.tag_id >> 24)};
    uint8_t itv[2] = {(uint8_t)(s_cfg.interval_s), (uint8_t)(s_cfg.interval_s >> 8)};
    uint8_t txp = (uint8_t)s_cfg.tx_power_dbm;
    s_chr_tag_id->setValue(id, sizeof(id));
    s_chr_interval->setValue(itv, sizeof(itv));
    s_chr_txpwr->setValue(&txp, 1);

    char info[192];
    int n = snprintf(info, sizeof(info),
                     "{\"fw\":\"%s\",\"id\":\"%08lx\",\"ctr\":%lu,\"bat_mv\":%u,"
                     "\"prov\":%d,\"interval\":%u,\"txpwr\":%d,\"key_set\":%d,\"err\":%d}",
                     TAG_FW_VERSION, (unsigned long)s_cfg.tag_id, (unsigned long)s_counter,
                     s_batt_mv, s_cfg.provisioned, s_cfg.interval_s, s_cfg.tx_power_dbm,
                     s_key_written ? 1 : 0, s_bad_write ? 1 : 0);
    if (n > 0) s_chr_info->setValue((const uint8_t *)info, (size_t)n);
}

/* ------------------------------------------------------------------------- advertising */

static void start_adv(void)
{
#if TAG_HAVE_EXT_ADV
    NimBLEDevice::getAdvertising()->start(0);          /* already running -> harmless */
#else
    NimBLEDevice::getAdvertising()->start();
#endif
}

static void setup_adv(void)
{
    /* adv data: flags (LE general discoverable) + complete list of 128-bit UUIDs */
    uint8_t adv[3 + 18];
    adv[0] = 0x02; adv[1] = 0x01; adv[2] = 0x06;
    adv[3] = 17;   adv[4] = 0x07;
    memcpy(&adv[5], SVC_UUID_LE, 16);

    /* scan response: complete local name */
    char name[16];
    snprintf(name, sizeof(name), "UTAG-%08lX", (unsigned long)s_cfg.tag_id);
    size_t nlen = strlen(name);
    uint8_t rsp[2 + sizeof(name)];
    rsp[0] = (uint8_t)(nlen + 1);
    rsp[1] = 0x09;
    memcpy(&rsp[2], name, nlen);

#if TAG_HAVE_EXT_ADV
    NimBLEExtAdvertisement ad(BLE_HCI_LE_PHY_1M, BLE_HCI_LE_PHY_1M);
    ad.setLegacyAdvertising(true);
    ad.setConnectable(true);
    ad.setScannable(true);
    ad.setMinInterval(160);                              /* 100 ms */
    ad.setMaxInterval(240);                              /* 150 ms */
    ad.setPrimaryChannels(true, true, true);
    ad.setTxPower(0);
    ad.setData(adv, sizeof(adv));
    NimBLEExtAdvertisement sr(BLE_HCI_LE_PHY_1M, BLE_HCI_LE_PHY_1M);
    sr.setLegacyAdvertising(true);
    sr.setData(rsp, nlen + 2);
    NimBLEExtAdvertising *a = NimBLEDevice::getAdvertising();
    a->setInstanceData(0, ad);
    a->setScanResponseData(0, sr);
#else
    NimBLEAdvertising *a = NimBLEDevice::getAdvertising();
    NimBLEAdvertisementData ad, sr;
    ad.addData(adv, sizeof(adv));
    sr.addData(rsp, nlen + 2);
    a->setAdvertisementData(ad);
    a->setScanResponseData(sr);
    a->enableScanResponse(true);
    a->setConnectableMode(BLE_GAP_CONN_MODE_UND);
    a->setDiscoverableMode(BLE_GAP_DISC_MODE_GEN);
    a->setMinInterval(160);
    a->setMaxInterval(240);
#endif
}

/* ------------------------------------------------------------------------- callbacks */

class ProvServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer *srv, NimBLEConnInfo &ci) override
    {
        (void)srv;
        s_conn = ci.getConnHandle();
#if TAG_PROV_REQUIRE_MITM
        NimBLEDevice::startSecurity(ci.getConnHandle());  /* peripheral security request */
#endif
    }
    void onDisconnect(NimBLEServer *srv, NimBLEConnInfo &ci, int reason) override
    {
        (void)srv; (void)ci; (void)reason;
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        start_adv();
    }
    uint32_t onPassKeyDisplay() override
    {
        return TAG_PROV_PASSKEY;                           /* static passkey (display-only) */
    }
};

class ProvChrCallbacks : public NimBLECharacteristicCallbacks {
public:
    explicit ProvChrCallbacks(int id) : m_id(id) {}

    void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &ci) override
    {
        (void)ci;
        NimBLEAttValue v = c->getValue();
        const uint8_t *d = v.data();
        size_t len = v.size();
        bool ok = false;

        switch (m_id) {
        case CHR_TAG_ID:
            if (len == 4) {
                uint32_t id = get_le32(d);
                if (id != 0 && id != 0xFFFFFFFFu) { s_cfg.tag_id = id; ok = true; }
            }
            break;
        case CHR_KEY:
            if (len == TAG_KEY_LEN) {
                memcpy(s_cfg.key, d, TAG_KEY_LEN);
                s_key_written = true;
                ok = true;
            }
            c->setValue((const uint8_t *)"", 0);          /* never keep the key readable */
            break;
        case CHR_INTERVAL:
            if (len == 2) {
                uint16_t s = (uint16_t)(d[0] | (d[1] << 8));
                if (s >= TAG_MIN_INTERVAL_S && s <= TAG_MAX_INTERVAL_S) { s_cfg.interval_s = s; ok = true; }
            }
            break;
        case CHR_TXPWR:
            if (len == 1 && (int8_t)d[0] >= -24 && (int8_t)d[0] <= 20) {
                s_cfg.tx_power_dbm = (int8_t)d[0];
                ok = true;
            }
            break;
        case CHR_COMMIT:
            if (len == 1 && d[0] == 0xA5 && !s_bad_write) {
                s_commit = true;
                ok = true;
            }
            break;
        default:
            break;
        }
        if (!ok) s_bad_write = true;
        refresh_values();                                  /* restore readable values */
    }

private:
    int m_id;
};

/* ------------------------------------------------------------------------- entry */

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

    char name[16];
    snprintf(name, sizeof(name), "UTAG-%08lX", (unsigned long)s_cfg.tag_id);
    NimBLEDevice::init(name);
    NimBLEDevice::setPower(0);
    NimBLEDevice::setSecurityAuth(false, TAG_PROV_REQUIRE_MITM ? true : false, true); /* no bond, MITM, SC */
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);
    NimBLEDevice::setSecurityPasskey(TAG_PROV_PASSKEY);

    NimBLEServer *srv = NimBLEDevice::createServer();
    srv->setCallbacks(new ProvServerCallbacks());
    NimBLEService *svc = srv->createService(UUID_SVC);

    s_chr_tag_id = svc->createCharacteristic(UUID_TAG_ID, NIMBLE_PROPERTY::READ | WR_PROPS, 4);
    NimBLECharacteristic *key = svc->createCharacteristic(UUID_KEY, WR_PROPS, TAG_KEY_LEN);
    s_chr_interval = svc->createCharacteristic(UUID_INTERVAL, NIMBLE_PROPERTY::READ | WR_PROPS, 2);
    s_chr_txpwr = svc->createCharacteristic(UUID_TXPWR, NIMBLE_PROPERTY::READ | WR_PROPS, 1);
    s_chr_info = svc->createCharacteristic(UUID_INFO, NIMBLE_PROPERTY::READ, 192);
    NimBLECharacteristic *commit = svc->createCharacteristic(UUID_COMMIT, WR_PROPS, 1);

    s_chr_tag_id->setCallbacks(new ProvChrCallbacks(CHR_TAG_ID));
    key->setCallbacks(new ProvChrCallbacks(CHR_KEY));
    s_chr_interval->setCallbacks(new ProvChrCallbacks(CHR_INTERVAL));
    s_chr_txpwr->setCallbacks(new ProvChrCallbacks(CHR_TXPWR));
    commit->setCallbacks(new ProvChrCallbacks(CHR_COMMIT));
    refresh_values();
    svc->start();

    setup_adv();
    start_adv();

#if TAG_LED_GPIO >= 0
    pinMode(TAG_LED_GPIO, OUTPUT);
#endif
    const uint32_t start = millis();
    const uint32_t window = (uint32_t)TAG_REG_WINDOW_S * 1000UL;
    const uint32_t max_window = window * 2;          /* extend while a phone/PC is connected */
    int led = 0;

    while (!s_commit) {
        uint32_t elapsed = millis() - start;
        bool connected = (s_conn != BLE_HS_CONN_HANDLE_NONE);
        if ((elapsed > window && !connected) || elapsed > max_window) {
            break;
        }
#if TAG_LED_GPIO >= 0
        led ^= 1;
        digitalWrite(TAG_LED_GPIO, led);
#else
        (void)led;
#endif
        delay(250);
    }

    if (s_commit) {
        if (s_key_written) {
            s_cfg.provisioned = 1;
        }
        tag_cfg_save(&s_cfg);
        delay(500);                                  /* let the write response go out */
        if (s_conn != BLE_HS_CONN_HANDLE_NONE) {
            srv->disconnect(s_conn);
            delay(200);
        }
    }
#if TAG_LED_GPIO >= 0
    digitalWrite(TAG_LED_GPIO, LOW);
#endif
    restart_to_beacon();
}
