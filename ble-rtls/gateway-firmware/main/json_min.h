#pragma once
#include <stdbool.h>

/* Minimal extractor for "key":"value" in a flat JSON object (values without escapes). */
bool gw_json_get_str(const char *json, int json_len, const char *key, char *out, int out_len);
