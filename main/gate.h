#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_netif.h"
#include "shop_config.h"

#define GUEST_CAPACITY 10
#define PORTAL_IP_TEXT "192.168.50.1"
#ifdef SHOP_CAPPORT_TEST
#define TEST_PORTAL_HOST "portal.test"
#define TEST_PORTAL_ORIGIN "https://" TEST_PORTAL_HOST
#define PORTAL_URL TEST_PORTAL_ORIGIN "/"
#define PORTAL_API_URL TEST_PORTAL_ORIGIN "/api/captive-portal"
#else
#define PORTAL_URL "http://" PORTAL_IP_TEXT "/"
#define PORTAL_API_URL PORTAL_URL "api/captive-portal"
#endif

void gate_init(esp_netif_t *ap_netif, esp_netif_t *sta_netif, const shop_config_t *config);
esp_err_t gate_start(void);
void gate_update_upstream(const esp_netif_ip_info_t *ip_info);
void gate_register_client(const uint8_t mac[6], uint32_t ip_network_order);
void gate_remove_client(const uint8_t mac[6]);
bool gate_client_authorized(uint32_t ip_network_order, const uint8_t mac[6]);
bool gate_client_registered(uint32_t ip_network_order, const uint8_t mac[6]);
int gate_redeem(uint32_t ip_network_order, const char *code, unsigned *remaining_seconds);
unsigned gate_remaining_seconds(uint32_t ip_network_order);
