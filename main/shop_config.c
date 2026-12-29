#include "shop_config.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_random.h"

static const char *TAG = "shop_config";

static bool copy_string(char *dst, size_t cap, const char *src)
{
    size_t len = strlen(src);
    if (!cap || len >= cap) return false;
    memcpy(dst, src, len + 1);
    return true;
}

static esp_err_t load_string(nvs_handle_t nvs, const char *key, char *dst, size_t cap)
{
    size_t len = cap;
    esp_err_t err = nvs_get_str(nvs, key, dst, &len);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

static void generate_admin_key(char key[64])
{
    uint8_t bytes[16];
    static const char digits[] = "0123456789abcdef";
    esp_fill_random(bytes, sizeof bytes);
    for (size_t i = 0; i < sizeof bytes; ++i) {
        key[2 * i] = digits[bytes[i] >> 4];
        key[2 * i + 1] = digits[bytes[i] & 15];
    }
    key[sizeof bytes * 2] = 0;
    ESP_LOGW(TAG, "Initial administrator passphrase (record it securely): %s", key);
}

static bool valid_link(const shop_link_t *link)
{
    size_t label_len = strlen(link->label);
    size_t url_len = strlen(link->url);
    if (!label_len || label_len >= sizeof link->label || url_len < 9 ||
        url_len >= sizeof link->url || strncmp(link->url, "https://", 8)) return false;
    const char *host = link->url + 8;
    if (!*host || *host == '/' || *host == '?' || *host == '#') return false;
    for (const unsigned char *p = (const unsigned char *)link->label; *p; ++p)
        if (*p < 0x20 || *p == 0x7f) return false;
    for (const unsigned char *p = (const unsigned char *)link->url; *p; ++p)
        if (*p <= 0x20 || *p == 0x7f || *p == '\\' || *p == '"') return false;
    const char *authority_end = strpbrk(host, "/?#");
    size_t authority_len = authority_end ? (size_t)(authority_end - host) : strlen(host);
    if (!authority_len || memchr(host, '@', authority_len)) return false;
    return true;
}

static bool valid_venue_url(const char *url)
{
    if (!url[0]) return true;
    size_t len = strlen(url);
    if (len < 9 || len >= SHOP_VENUE_URL_SIZE || strncmp(url, "https://", 8))
        return false;
    const char *host = url + 8;
    if (!*host || *host == '/' || *host == '?' || *host == '#') return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= 0x20 || *p == 0x7f || *p == '\\' || *p == '"') return false;
    const char *authority_end = strpbrk(host, "/?#");
    size_t authority_len = authority_end ? (size_t)(authority_end - host) : strlen(host);
    return authority_len && !memchr(host, '@', authority_len);
}

bool shop_config_valid(const shop_config_t *c)
{
    if (!c || !*c->uplink_ssid || strlen(c->uplink_ssid) > 32 ||
        !*c->guest_ssid || strlen(c->guest_ssid) > 32 ||
        strlen(c->uplink_password) < 8 || strlen(c->uplink_password) > 63 ||
        strlen(c->guest_password) < 8 || strlen(c->guest_password) > 63 ||
        strlen(c->voucher) < 6 || strlen(c->voucher) > 32 ||
        strlen(c->admin_key) < 12 || strlen(c->admin_key) > 63 ||
        !valid_venue_url(c->venue_url) ||
        !c->session_minutes || c->session_minutes > 1440 ||
        c->link_count > SHOP_LINK_CAPACITY ||
        !strcmp(c->uplink_ssid, c->guest_ssid) ||
        !strcmp(c->uplink_password, c->guest_password) ||
        !strcmp(c->voucher, c->uplink_password) ||
        !strcmp(c->voucher, c->guest_password) ||
        !strcmp(c->admin_key, c->uplink_password) ||
        !strcmp(c->admin_key, c->guest_password) ||
        !strcmp(c->admin_key, c->voucher)) return false;
    for (const char *p = c->voucher; *p; ++p)
        if (!isalnum((unsigned char)*p)) return false;
    for (size_t i = 0; i < c->link_count; ++i)
        if (!valid_link(&c->links[i])) return false;
    return true;
}

esp_err_t shop_config_load(shop_config_t *c)
{
    if (!c) return ESP_ERR_INVALID_ARG;
    memset(c, 0, sizeof *c);
    if (!copy_string(c->uplink_ssid, sizeof c->uplink_ssid, CONFIG_SHOP_UPLINK) ||
        !copy_string(c->uplink_password, sizeof c->uplink_password, CONFIG_SHOP_KEY) ||
        !copy_string(c->guest_ssid, sizeof c->guest_ssid, CONFIG_SHOP_NAME) ||
        !copy_string(c->guest_password, sizeof c->guest_password, CONFIG_SHOP_PASS) ||
        !copy_string(c->voucher, sizeof c->voucher, CONFIG_SHOP_PORTAL_TEST_CODE) ||
        !copy_string(c->admin_key, sizeof c->admin_key, CONFIG_SHOP_ADMIN_KEY))
        return ESP_ERR_INVALID_SIZE;
    c->session_minutes = CONFIG_SHOP_SESSION_MINUTES;
#ifdef SHOP_CAPPORT_TEST
    copy_string(c->venue_url, sizeof c->venue_url, "https://portal.test/venue");
#endif
    c->link_count = 1;
    copy_string(c->links[0].label, sizeof c->links[0].label, "fde2e.com");
    copy_string(c->links[0].url, sizeof c->links[0].url, "https://fde2e.com/");

    nvs_handle_t nvs;
    esp_err_t err = nvs_open("shopcfg", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    size_t stored_len = 0;
    esp_err_t stored_err = nvs_get_str(nvs, "up_ssid", NULL, &stored_len);
    bool stored = stored_err == ESP_OK;
    if (stored_err != ESP_OK && stored_err != ESP_ERR_NVS_NOT_FOUND) err = stored_err;
    if (err == ESP_OK) err = load_string(nvs, "up_ssid", c->uplink_ssid, sizeof c->uplink_ssid);
    if (err == ESP_OK) err = load_string(nvs, "up_pass", c->uplink_password, sizeof c->uplink_password);
    if (err == ESP_OK) err = load_string(nvs, "guest", c->guest_ssid, sizeof c->guest_ssid);
    if (err == ESP_OK) err = load_string(nvs, "g_pass", c->guest_password, sizeof c->guest_password);
    if (err == ESP_OK) err = load_string(nvs, "voucher", c->voucher, sizeof c->voucher);
    if (err == ESP_OK) err = load_string(nvs, "admin_key", c->admin_key, sizeof c->admin_key);
    if (err == ESP_OK) err = load_string(nvs, "venue_url", c->venue_url, sizeof c->venue_url);
    uint16_t minutes;
    if (err == ESP_OK) {
        esp_err_t value_err = nvs_get_u16(nvs, "minutes", &minutes);
        if (value_err == ESP_OK) c->session_minutes = minutes;
        else if (value_err != ESP_ERR_NVS_NOT_FOUND) err = value_err;
    }
    uint8_t count;
    if (err == ESP_OK) {
        esp_err_t value_err = nvs_get_u8(nvs, "link_count", &count);
        if (value_err == ESP_OK) {
            if (count > SHOP_LINK_CAPACITY) err = ESP_ERR_INVALID_SIZE;
            else {
                c->link_count = count;
                for (size_t i = 0; i < c->link_count && err == ESP_OK; ++i) {
                    char name_key[] = {'l', 'n', (char)('0' + i), 0};
                    char url_key[] = {'l', 'u', (char)('0' + i), 0};
                    err = nvs_get_str(nvs, name_key, c->links[i].label, &(size_t){sizeof c->links[i].label});
                    if (err == ESP_OK)
                        err = nvs_get_str(nvs, url_key, c->links[i].url, &(size_t){sizeof c->links[i].url});
                }
            }
        } else if (value_err != ESP_ERR_NVS_NOT_FOUND) err = value_err;
    }
    uint8_t admin_ready = 0;
    bool has_admin_ready = false;
    if (err == ESP_OK) {
        esp_err_t value_err = nvs_get_u8(nvs, "admin_ready", &admin_ready);
        if (value_err == ESP_OK) has_admin_ready = admin_ready == 1;
        else if (value_err != ESP_ERR_NVS_NOT_FOUND) err = value_err;
    }
    nvs_close(nvs);
    if (err != ESP_OK) return err;
    bool configured_admin_key = CONFIG_SHOP_ADMIN_KEY[0] != 0;
    if (!has_admin_ready && configured_admin_key &&
        !copy_string(c->admin_key, sizeof c->admin_key, CONFIG_SHOP_ADMIN_KEY))
        return ESP_ERR_INVALID_SIZE;
    bool generated_admin_key = !c->admin_key[0];
    if (generated_admin_key) generate_admin_key(c->admin_key);
    if (!stored || generated_admin_key || (!has_admin_ready && configured_admin_key)) {
        esp_err_t save_err = shop_config_save(c);
        if (save_err != ESP_OK) return save_err;
    }
    return shop_config_valid(c) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t shop_config_save(const shop_config_t *c)
{
    if (!shop_config_valid(c)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("shopcfg", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
#define SAVE_STR(key, value) do { if (err == ESP_OK) err = nvs_set_str(nvs, key, value); } while (0)
    SAVE_STR("up_ssid", c->uplink_ssid);
    SAVE_STR("up_pass", c->uplink_password);
    SAVE_STR("guest", c->guest_ssid);
    SAVE_STR("g_pass", c->guest_password);
    SAVE_STR("voucher", c->voucher);
    SAVE_STR("admin_key", c->admin_key);
    SAVE_STR("venue_url", c->venue_url);
    if (err == ESP_OK) err = nvs_set_u16(nvs, "minutes", c->session_minutes);
    if (err == ESP_OK) err = nvs_set_u8(nvs, "link_count", (uint8_t)c->link_count);
    if (err == ESP_OK) err = nvs_set_u8(nvs, "admin_ready", 1);
    for (size_t i = 0; i < c->link_count && err == ESP_OK; ++i) {
        char name_key[] = {'l', 'n', (char)('0' + i), 0};
        char url_key[] = {'l', 'u', (char)('0' + i), 0};
        err = nvs_set_str(nvs, name_key, c->links[i].label);
        if (err == ESP_OK) err = nvs_set_str(nvs, url_key, c->links[i].url);
    }
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
#undef SAVE_STR
}
