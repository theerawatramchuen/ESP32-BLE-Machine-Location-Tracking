/* Host test: tag payload builder <-> gateway parser <-> batch JSON.
 * Build: see tests/host/run.sh. Prints a test vector that tests/host/check_vector.py
 * verifies against the server's Python implementation. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "payload.h"
#include "adv_parse.h"
#include "agg.h"
#include "json_min.h"

int main(void)
{
    uint8_t key[16];
    for (int i = 0; i < 16; i++) key[i] = (uint8_t)(0x10 + i);
    uint8_t adv[TAG_ADV_LEN];

    int n = tag_build_adv(adv, sizeof(adv), 0xFFFF, 0x0A1B2C3D, 123456, 3870,
                          TAG_FLAG_COLD_BOOT, key);
    assert(n == TAG_ADV_LEN);
    assert(adv[3] == 20 && adv[4] == 0xFF);
    assert(tag_batt_decode(tag_batt_encode(3870)) == 3870);
    assert(tag_batt_encode(0) == 0);
    assert(tag_batt_decode(tag_batt_encode(4200)) == 4200);

    tag_adv_t t;
    assert(tag_adv_parse(adv, sizeof(adv), 0xFFFF, &t));
    assert(t.tag_id == 0x0A1B2C3D && t.counter == 123456 && t.flags == TAG_FLAG_COLD_BOOT);
    assert(tag_batt_decode(t.batt_raw) == 3870);
    assert(memcmp(t.mac, &adv[20], 4) == 0);
    assert(!tag_adv_parse(adv, sizeof(adv), 0x02E5, &t));       /* wrong company      */
    assert(!tag_adv_parse(adv, 10, 0xFFFF, &t));                /* truncated          */
    uint8_t other[] = {0x02, 0x01, 0x06, 0x03, 0xFF, 0x4C, 0x00};
    assert(!tag_adv_parse(other, sizeof(other), 0xFFFF, &t));

    /* aggregation */
    agg_table_t tab;
    assert(agg_table_init(&tab, 64));
    int8_t rs[] = {-70, -60, -65, -90, -62};
    for (int i = 0; i < 5; i++) agg_table_add(&tab, &t, rs[i], 1000 + i);
    tag_adv_t t2 = t; t2.tag_id = 0x11111111; t2.counter = 5;
    agg_table_add(&tab, &t2, -80, 2000);
    tag_adv_t t3 = t; t3.counter = 123457; t3.batt_raw = 1;
    agg_table_add(&tab, &t3, -66, 3000);
    assert(tab.used == 2);

    char buf[2048];
    size_t cur = 0;
    int len = agg_build_json(&tab, &cur, 50, buf, sizeof(buf), "gw-test", 1767000000000LL, 7, 0, 10, true);
    assert(len > 0);
    printf("JSON %s\n", buf);
    assert(strstr(buf, "\"id\":\"0a1b2c3d\",\"n\":6,\"rmax\":-60,\"rmed\":-65"));
    assert(strstr(buf, "\"ctr\":123457"));
    assert(agg_build_json(&tab, &cur, 50, buf, sizeof(buf), "gw", 0, 0, 1, 10, true) == 0);

    /* pagination: 1 item per message */
    cur = 0;
    int parts = 0;
    while (agg_build_json(&tab, &cur, 1, buf, sizeof(buf), "gw", 0, 0, parts, 10, true) > 0) parts++;
    assert(parts == 2);

    /* table full -> drops, no overflow */
    agg_table_t small;
    agg_table_init(&small, 10);
    for (uint32_t i = 0; i < 50; i++) { tag_adv_t x = t; x.tag_id = i + 1; agg_table_add(&small, &x, -50, 0); }
    assert(small.used == 9 && small.dropped == 41);

    char url[64];
    const char *cmd = "{\"cmd\": \"ota\", \"url\":\"https://x/fw.bin\"}";
    assert(gw_json_get_str(cmd, (int)strlen(cmd), "url", url, sizeof(url)) && strcmp(url, "https://x/fw.bin") == 0);
    assert(gw_json_get_str(cmd, (int)strlen(cmd), "cmd", url, sizeof(url)) && strcmp(url, "ota") == 0);
    assert(!gw_json_get_str(cmd, (int)strlen(cmd), "nope", url, sizeof(url)));

    printf("VECTOR ");
    for (int i = 0; i < TAG_ADV_LEN; i++) printf("%02x", adv[i]);
    printf("\nALL HOST TESTS PASSED\n");
    return 0;
}
