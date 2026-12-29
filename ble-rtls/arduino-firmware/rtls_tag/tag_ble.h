/* NimBLE-Arduino feature detection shared by the beacon burst and provisioning mode.
 *
 * TAG_HAVE_EXT_ADV = 1 when NimBLE-Arduino was built with extended advertising
 * (PlatformIO: build_flags -D CONFIG_BT_NIMBLE_EXT_ADV=1, Arduino IDE: uncomment
 * "#define CONFIG_BT_NIMBLE_EXT_ADV 1" in libraries/NimBLE-Arduino/src/nimconfig.h).
 * With it the controller stops after exactly TAG_ADV_EVENTS events (max_events), exactly like
 * the ESP-IDF firmware. Without it a time-limited legacy burst is used (3, rarely 4 events). */
#pragma once
#include <NimBLEDevice.h>

#if (defined(CONFIG_BT_NIMBLE_EXT_ADV) && CONFIG_BT_NIMBLE_EXT_ADV) || \
    (defined(MYNEWT_VAL_BLE_EXT_ADV) && MYNEWT_VAL_BLE_EXT_ADV)
#define TAG_HAVE_EXT_ADV 1
#else
#define TAG_HAVE_EXT_ADV 0
#endif
