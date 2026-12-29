#pragma once
#include "gate.h"
#include "policy.h"
#include "shop_config.h"
extern esp_netif_t *sta;
void start_web(shop_config_t *config);
void start_dns(void);
bool online(void);
