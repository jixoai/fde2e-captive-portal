#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define SHOP_LINK_CAPACITY 5
#define SHOP_LINK_LABEL_SIZE 64
#define SHOP_LINK_URL_SIZE 256
#define SHOP_VENUE_URL_SIZE 256

typedef struct {
    char label[SHOP_LINK_LABEL_SIZE];
    char url[SHOP_LINK_URL_SIZE];
} shop_link_t;

typedef struct {
    char uplink_ssid[33];
    char uplink_password[64];
    char guest_ssid[33];
    char guest_password[64];
    char voucher[33];
    char admin_key[64];
    char venue_url[SHOP_VENUE_URL_SIZE];
    uint16_t session_minutes;
    size_t link_count;
    shop_link_t links[SHOP_LINK_CAPACITY];
} shop_config_t;

esp_err_t shop_config_load(shop_config_t *config);
esp_err_t shop_config_save(const shop_config_t *config);
bool shop_config_valid(const shop_config_t *config);
