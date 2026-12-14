#pragma once
#include <stdint.h>
#include "esp_err.h"

/* Answer DNS on the rescue AP's address (host byte order). Idempotent. */
esp_err_t pl_captive_dns_start(uint32_t ap_ip);
