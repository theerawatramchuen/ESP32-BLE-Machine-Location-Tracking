#include <stdio.h>
#include <string.h>
#include "json_min.h"

bool gw_json_get_str(const char *json, int json_len, const char *key, char *out, int out_len)
{
    char pat[48];
    int plen = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (plen <= 0 || plen >= (int)sizeof(pat) || out_len < 1) return false;
    for (int i = 0; i + plen <= json_len; i++) {
        if (memcmp(json + i, pat, (size_t)plen) != 0) continue;
        int j = i + plen;
        while (j < json_len && (json[j] == ' ' || json[j] == '\t')) j++;
        if (j >= json_len || json[j] != ':') continue;      /* it was a value, not a key */
        j++;
        while (j < json_len && (json[j] == ' ' || json[j] == '\t')) j++;
        if (j >= json_len || json[j] != '"') return false;
        j++;
        int k = 0;
        while (j < json_len && json[j] != '"') {
            if (json[j] == '\\' || k + 1 >= out_len) return false;
            out[k++] = json[j++];
        }
        if (j >= json_len) return false;
        out[k] = '\0';
        return true;
    }
    return false;
}
