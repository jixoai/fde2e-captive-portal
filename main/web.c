#include "portal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

extern const char page[] asm("_binary_index_html_start");
extern const char admin_page[] asm("_binary_admin_html_start");

static shop_config_t *shop_config;
static char admin_token[33];
static int64_t admin_token_expires;
static uint32_t failed_login_ip;
static unsigned failed_login_count;
static int64_t login_block_until;

typedef struct {
    uint32_t ip;
    size_t index;
    int64_t expires;
} handoff_pending_t;

static handoff_pending_t pending_handoffs[GUEST_CAPACITY];

typedef struct {
    wifi_config_t ap;
    wifi_config_t sta;
    bool uplink_changed;
} pending_wifi_config_t;

static bool constant_time_equal(const char *a, const char *b)
{
    size_t alen = strlen(a), blen = strlen(b);
    size_t n = alen > blen ? alen : blen;
    unsigned diff = (unsigned)(alen ^ blen);
    for (size_t i = 0; i < n; ++i) {
        unsigned ca = i < alen ? (uint8_t)a[i] : 0;
        unsigned cb = i < blen ? (uint8_t)b[i] : 0;
        diff |= ca ^ cb;
    }
    return diff == 0;
}

static void remember_handoff(uint32_t ip, size_t index)
{
    int64_t now = esp_timer_get_time();
    handoff_pending_t *slot = NULL;
    for (size_t i = 0; i < GUEST_CAPACITY; ++i) {
        if (pending_handoffs[i].ip == ip) {
            if (pending_handoffs[i].expires > now) return;
            slot = &pending_handoffs[i];
            break;
        }
        if (pending_handoffs[i].expires <= now) {
            slot = &pending_handoffs[i];
        }
    }
    if (slot) {
        slot->ip = ip;
        slot->index = index;
        slot->expires = now + 120LL * 1000000;
    }
}

static bool take_handoff(uint32_t ip, size_t *index)
{
    int64_t now = esp_timer_get_time();
    for (size_t i = 0; i < GUEST_CAPACITY; ++i) {
        if (pending_handoffs[i].ip == ip) {
            if (pending_handoffs[i].expires <= now) {
                memset(&pending_handoffs[i], 0, sizeof pending_handoffs[i]);
                return false;
            }
            *index = pending_handoffs[i].index;
            memset(&pending_handoffs[i], 0, sizeof pending_handoffs[i]);
            return true;
        }
    }
    return false;
}

static bool read_body(httpd_req_t *r, size_t limit, char **body)
{
    if (r->content_len <= 0 || (size_t)r->content_len > limit) return false;
    char *data = malloc((size_t)r->content_len + 1);
    if (!data) return false;
    size_t done = 0;
    while (done < (size_t)r->content_len) {
        int n = httpd_req_recv(r, data + done, (size_t)r->content_len - done);
        if (n <= 0) {
            free(data);
            return false;
        }
        done += (size_t)n;
    }
    data[done] = 0;
    *body = data;
    return true;
}

static esp_err_t send_json(httpd_req_t *r, cJSON *json)
{
    char *data = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (!data) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON allocation failed");
    httpd_resp_set_type(r, "application/json; charset=utf-8");
    esp_err_t result = httpd_resp_sendstr(r, data);
    free(data);
    return result;
}

static cJSON *parse_body(httpd_req_t *r, size_t limit)
{
    char *body = NULL;
    if (!read_body(r, limit, &body)) return NULL;
    cJSON *json = cJSON_Parse(body);
    free(body);
    return json;
}

static void make_token(void)
{
    uint8_t random[16];
    esp_fill_random(random, sizeof random);
    for (size_t i = 0; i < sizeof random; ++i)
        snprintf(admin_token + i * 2, 3, "%02x", random[i]);
    admin_token[32] = 0;
    admin_token_expires = esp_timer_get_time() + 30LL * 60 * 1000000;
}

static bool authorized_admin(httpd_req_t *r)
{
    char token[40];
    return admin_token[0] && esp_timer_get_time() < admin_token_expires &&
        httpd_req_get_hdr_value_str(r, "X-Admin-Token", token, sizeof token) == ESP_OK &&
        constant_time_equal(token, admin_token);
}

static void apply_wifi_task(void *arg)
{
    pending_wifi_config_t *pending = arg;
    vTaskDelay(pdMS_TO_TICKS(3000));
    esp_err_t ap_err = esp_wifi_set_config(WIFI_IF_AP, &pending->ap);
    esp_err_t sta_err = esp_wifi_set_config(WIFI_IF_STA, &pending->sta);
    if (ap_err != ESP_OK || sta_err != ESP_OK) {
        ESP_LOGE("shop_web", "Could not apply Wi-Fi settings, AP=%s STA=%s",
                 esp_err_to_name(ap_err), esp_err_to_name(sta_err));
    }
    if (pending->uplink_changed) {
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(250));
        esp_wifi_connect();
    }
    free(pending);
    vTaskDelete(NULL);
}

static bool set_optional_string(const cJSON *object, const char *name, char *dst, size_t cap)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!item) return true;
    if (!cJSON_IsString(item) || !item->valuestring) return false;
    if (!item->valuestring[0]) return true;
    size_t len = strlen(item->valuestring);
    if (len >= cap) return false;
    memcpy(dst, item->valuestring, len + 1);
    return true;
}

static cJSON *config_json(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *links = cJSON_CreateArray();
    if (!root || !links) {
        cJSON_Delete(root);
        cJSON_Delete(links);
        return NULL;
    }
    cJSON_AddStringToObject(root, "uplinkSsid", shop_config->uplink_ssid);
    cJSON_AddStringToObject(root, "guestSsid", shop_config->guest_ssid);
    cJSON_AddNumberToObject(root, "sessionMinutes", shop_config->session_minutes);
    cJSON_AddBoolToObject(root, "hasVoucher", shop_config->voucher[0] != 0);
    cJSON_AddStringToObject(root, "venueUrl", shop_config->venue_url);
    cJSON_AddItemToObject(root, "links", links);
    for (size_t i = 0; i < shop_config->link_count; ++i) {
        cJSON *link = cJSON_CreateObject();
        if (!link) continue;
        cJSON_AddNumberToObject(link, "index", i);
        cJSON_AddStringToObject(link, "label", shop_config->links[i].label);
        cJSON_AddStringToObject(link, "url", shop_config->links[i].url);
        cJSON_AddItemToArray(links, link);
    }
    return root;
}

static esp_err_t admin_login(httpd_req_t *r, uint32_t peer_ip)
{
    int64_t now = esp_timer_get_time();
    if (peer_ip != failed_login_ip) {
        failed_login_ip = peer_ip;
        failed_login_count = 0;
        login_block_until = 0;
    }
    if (now < login_block_until) {
        httpd_resp_set_status(r, "429 Too Many Requests");
        return httpd_resp_sendstr(r, "Wait before trying again");
    }
    cJSON *body = parse_body(r, 256);
    const cJSON *password = body ? cJSON_GetObjectItemCaseSensitive(body, "password") : NULL;
    bool valid = cJSON_IsString(password) && password->valuestring &&
        constant_time_equal(password->valuestring, shop_config->admin_key);
    cJSON_Delete(body);
    if (!valid) {
        if (++failed_login_count >= 5) {
            failed_login_count = 0;
            login_block_until = now + 30LL * 1000000;
        }
        httpd_resp_set_status(r, "401 Unauthorized");
        return httpd_resp_sendstr(r, "Invalid passphrase");
    }
    failed_login_count = 0;
    login_block_until = 0;
    make_token();
    cJSON *reply = cJSON_CreateObject();
    if (!reply) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON allocation failed");
    cJSON_AddStringToObject(reply, "token", admin_token);
    return send_json(r, reply);
}

static esp_err_t update_config(httpd_req_t *r)
{
    cJSON *body = parse_body(r, 4096);
    if (!body || !cJSON_IsObject(body)) {
        cJSON_Delete(body);
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "Invalid configuration");
    }
    shop_config_t *next = malloc(sizeof *next);
    if (!next) {
        cJSON_Delete(body);
        return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "Configuration allocation failed");
    }
    *next = *shop_config;
    bool ok = set_optional_string(body, "uplinkSsid", next->uplink_ssid, sizeof next->uplink_ssid) &&
        set_optional_string(body, "uplinkPassword", next->uplink_password, sizeof next->uplink_password) &&
        set_optional_string(body, "guestSsid", next->guest_ssid, sizeof next->guest_ssid) &&
        set_optional_string(body, "guestPassword", next->guest_password, sizeof next->guest_password) &&
        set_optional_string(body, "voucher", next->voucher, sizeof next->voucher) &&
        set_optional_string(body, "newAdminKey", next->admin_key, sizeof next->admin_key);
    const cJSON *venue = cJSON_GetObjectItemCaseSensitive(body, "venueUrl");
    if (venue) {
        if (!cJSON_IsString(venue) || !venue->valuestring ||
            strlen(venue->valuestring) >= sizeof next->venue_url)
            ok = false;
        else
            strcpy(next->venue_url, venue->valuestring);
    }
    const cJSON *minutes = cJSON_GetObjectItemCaseSensitive(body, "sessionMinutes");
    if (!cJSON_IsNumber(minutes) || minutes->valuedouble < 1 || minutes->valuedouble > 1440 ||
        minutes->valuedouble != (double)minutes->valueint) ok = false;
    else next->session_minutes = (uint16_t)minutes->valueint;
    const cJSON *links = cJSON_GetObjectItemCaseSensitive(body, "links");
    if (!cJSON_IsArray(links) || cJSON_GetArraySize(links) > SHOP_LINK_CAPACITY) ok = false;
    if (ok) {
        next->link_count = (size_t)cJSON_GetArraySize(links);
        for (size_t i = 0; i < next->link_count; ++i) {
            const cJSON *item = cJSON_GetArrayItem(links, (int)i);
            const cJSON *label = cJSON_GetObjectItemCaseSensitive(item, "label");
            const cJSON *url = cJSON_GetObjectItemCaseSensitive(item, "url");
            if (!cJSON_IsObject(item) || !cJSON_IsString(label) || !cJSON_IsString(url) ||
                !label->valuestring || !url->valuestring ||
                strlen(label->valuestring) >= sizeof next->links[i].label ||
                strlen(url->valuestring) >= sizeof next->links[i].url) {
                ok = false;
                break;
            }
            strcpy(next->links[i].label, label->valuestring);
            strcpy(next->links[i].url, url->valuestring);
        }
    }
    cJSON_Delete(body);
    if (!ok || !shop_config_valid(next)) {
        free(next);
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST,
            "Use valid Wi-Fi settings, a 6-32 character voucher, an HTTPS venue URL, and HTTPS service links");
    }
    bool ap_changed = strcmp(next->guest_ssid, shop_config->guest_ssid) ||
        strcmp(next->guest_password, shop_config->guest_password);
    bool uplink_changed = strcmp(next->uplink_ssid, shop_config->uplink_ssid) ||
        strcmp(next->uplink_password, shop_config->uplink_password);
    bool wifi_changed = ap_changed || uplink_changed;
    esp_err_t err = shop_config_save(next);
    if (err != ESP_OK) {
        free(next);
        httpd_resp_set_status(r, "500 Internal Server Error");
        return httpd_resp_sendstr(r, "Unable to save settings");
    }
    *shop_config = *next;
    pending_wifi_config_t *pending = NULL;
    bool wifi_apply_scheduled = false;
    if (wifi_changed) {
        pending = calloc(1, sizeof *pending);
        if (pending) {
            pending->ap.ap.ssid_len = (uint8_t)strlen(next->guest_ssid);
            memcpy(pending->ap.ap.ssid, next->guest_ssid, pending->ap.ap.ssid_len);
            memcpy(pending->ap.ap.password, next->guest_password, strlen(next->guest_password));
            pending->ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
            pending->ap.ap.max_connection = GUEST_CAPACITY;
            pending->ap.ap.channel = 1;
            memcpy(pending->sta.sta.ssid, next->uplink_ssid, strlen(next->uplink_ssid));
            memcpy(pending->sta.sta.password, next->uplink_password, strlen(next->uplink_password));
            pending->sta.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
            pending->uplink_changed = uplink_changed;
            wifi_apply_scheduled = xTaskCreate(apply_wifi_task, "wifi_config_apply", 3072,
                                               pending, 5, NULL) == pdPASS;
            if (!wifi_apply_scheduled) {
                free(pending);
                pending = NULL;
            }
        }
    }
    free(next);
    cJSON *reply = cJSON_CreateObject();
    if (!reply) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON allocation failed");
    cJSON_AddBoolToObject(reply, "saved", true);
    cJSON_AddBoolToObject(reply, "wifiChanged", wifi_changed);
    cJSON_AddBoolToObject(reply, "wifiReconnectScheduled", wifi_apply_scheduled);
    esp_err_t sent = send_json(r, reply);
    return sent;
}

static esp_err_t handle_admin(httpd_req_t *r)
{
    if (!strcmp(r->uri, "/fde2e") || !strcmp(r->uri, "/fde2e/")) {
        if (r->method != HTTP_GET) return httpd_resp_send_err(r, HTTPD_405_METHOD_NOT_ALLOWED, "Method not allowed");
        httpd_resp_set_type(r, "text/html; charset=utf-8");
        return httpd_resp_sendstr(r, admin_page);
    }
    if (!strcmp(r->uri, "/fde2e/login") && r->method == HTTP_POST)
        return admin_login(r, 0);
    if (!strcmp(r->uri, "/fde2e/config") && r->method == HTTP_GET) {
        if (!authorized_admin(r)) return httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "Sign in required");
        return send_json(r, config_json());
    }
    if (!strcmp(r->uri, "/fde2e/config") && r->method == HTTP_POST) {
        if (!authorized_admin(r)) return httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "Sign in required");
        return update_config(r);
    }
    if (!strcmp(r->uri, "/fde2e/logout") && r->method == HTTP_POST) {
        if (!authorized_admin(r)) return httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "Sign in required");
        memset(admin_token, 0, sizeof admin_token);
        admin_token_expires = 0;
        return httpd_resp_sendstr(r, "OK");
    }
    return httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "Not found");
}

static esp_err_t send_services(httpd_req_t *r, uint32_t ip)
{
    if (!online() || !gate_remaining_seconds(ip))
        return httpd_resp_send_err(r, HTTPD_403_FORBIDDEN, "Redeem a voucher first");
    cJSON *array = cJSON_CreateArray();
    if (!array) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON allocation failed");
    for (size_t i = 0; i < shop_config->link_count; ++i) {
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        cJSON_AddNumberToObject(item, "index", i);
        cJSON_AddStringToObject(item, "label", shop_config->links[i].label);
        cJSON_AddStringToObject(item, "url", shop_config->links[i].url);
        cJSON_AddItemToArray(array, item);
    }
    return send_json(r, array);
}

static bool path_index(const char *uri, const char *prefix, size_t *index)
{
    size_t prefix_len = strlen(prefix);
    if (strncmp(uri, prefix, prefix_len)) return false;
    const char *p = uri + prefix_len;
    if (!*p || *p == '-' || *p == '+') return false;
    size_t value = 0;
    do {
        if (*p == '?' || *p == '#') break;
        if (*p < '0' || *p > '9' || value > (SIZE_MAX - (size_t)(*p - '0')) / 10) return false;
        value = value * 10 + (size_t)(*p - '0');
        ++p;
    } while (*p && *p != '?' && *p != '#');
    if (*p != 0 && *p != '?' && *p != '#') return false;
    *index = value;
    return true;
}

#ifdef SHOP_CAPPORT_TEST
#include "test_capport.h"
#endif

static esp_err_t handle(httpd_req_t *r)
{
    int fd = httpd_req_to_sockfd(r);
    struct sockaddr_in peer, local;
    socklen_t len = sizeof peer;
    if (getsockname(fd, (void *)&local, &len) || getpeername(fd, (void *)&peer, &len)) return ESP_FAIL;
    uint32_t ip = peer.sin_addr.s_addr;
    esp_netif_ip_info_t uplink_info = {0};
    bool on_uplink = esp_netif_get_ip_info(sta, &uplink_info) == ESP_OK && uplink_info.ip.addr &&
        local.sin_addr.s_addr == uplink_info.ip.addr;
    bool on_guest = local.sin_addr.s_addr == htonl(GATEWAY);
#ifdef SHOP_CAPPORT_TEST
    bool test_tls = ntohs(local.sin_port) == 443;
    if (test_tls && !on_guest) return httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "Not found");
#endif
    if (!on_guest && !on_uplink) return httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "Not found");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    httpd_resp_set_hdr(r, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(r, "X-Content-Type-Options", "nosniff");
    if (on_uplink) {
        uint32_t mask = ntohl(uplink_info.netmask.addr);
        if ((ntohl(ip) & mask) != (ntohl(uplink_info.ip.addr) & mask))
            return httpd_resp_send_err(r, HTTPD_403_FORBIDDEN, "Router LAN access required");
        char host[40], address[16];
        uint32_t addr = ntohl(uplink_info.ip.addr);
        snprintf(address, sizeof address, "%u.%u.%u.%u", (unsigned)(addr >> 24),
                 (unsigned)((addr >> 16) & 255), (unsigned)((addr >> 8) & 255), (unsigned)(addr & 255));
        char address_port[20];
        snprintf(address_port, sizeof address_port, "%s:80", address);
        if (httpd_req_get_hdr_value_str(r, "Host", host, sizeof host) != ESP_OK ||
            (strcmp(host, address) && strcmp(host, address_port)))
            return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "Use the router-side device IP");
#ifdef SHOP_CAPPORT_TEST
        if (r->method == HTTP_GET && !strcmp(r->uri, TEST_CA_PATH))
            return send_test_ca(r);
#endif
        return handle_admin(r);
    }
    char host[40];
    bool own = httpd_req_get_hdr_value_str(r, "Host", host, sizeof host) == ESP_OK &&
        (!strcmp(host, PORTAL_IP_TEXT) || !strcmp(host, PORTAL_IP_TEXT ":80"));
    bool api = !strcmp(r->uri, "/api/captive-portal");
#ifdef SHOP_CAPPORT_TEST
    if (!test_tls && own && r->method == HTTP_GET && !strcmp(r->uri, TEST_CA_PATH))
        return send_test_ca(r);
    if (test_tls) {
        if (httpd_req_get_hdr_value_str(r, "Host", host, sizeof host) != ESP_OK ||
            (strcasecmp(host, TEST_PORTAL_HOST) && strcasecmp(host, TEST_PORTAL_HOST ":443")))
            return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "Use " TEST_PORTAL_ORIGIN);
        own = true;
        if (r->method == HTTP_GET && api) return send_test_capport(r, ip);
        if (r->method == HTTP_GET && !strcmp(r->uri, "/venue")) {
            ESP_LOGI("shop_test", "Venue page GET");
            httpd_resp_set_type(r, "text/html; charset=utf-8");
            return httpd_resp_sendstr(r, page);
        }
    }
#endif
    size_t handoff = 0;
    if ((r->method == HTTP_GET || r->method == HTTP_POST) && own &&
        path_index(r->uri, "/arm/", &handoff)) {
        if (!online() || !gate_remaining_seconds(ip) || handoff >= shop_config->link_count)
            return httpd_resp_send_err(r, HTTPD_403_FORBIDDEN, "Redeem a voucher first");
        remember_handoff(ip, handoff);
        if (r->method == HTTP_POST) return httpd_resp_sendstr(r, "Armed");
        httpd_resp_set_status(r, "204 No Content");
        return httpd_resp_send(r, NULL, 0);
    }
    if (r->method == HTTP_GET && own && path_index(r->uri, "/handoff/", &handoff)) {
        if (!online() || !gate_remaining_seconds(ip) || handoff >= shop_config->link_count)
            return httpd_resp_send_err(r, HTTPD_403_FORBIDDEN, "Redeem a voucher first");
        remember_handoff(ip, handoff);
        httpd_resp_set_status(r, "302 Found");
        httpd_resp_set_hdr(r, "Location", shop_config->links[handoff].url);
        httpd_resp_set_hdr(r, "Referrer-Policy", "no-referrer");
        return httpd_resp_sendstr(r, "Opening service");
    }
    if (r->method == HTTP_GET && online() && gate_remaining_seconds(ip) &&
        take_handoff(ip, &handoff) && handoff < shop_config->link_count) {
        httpd_resp_set_status(r, "302 Found");
        httpd_resp_set_hdr(r, "Location", shop_config->links[handoff].url);
        httpd_resp_set_hdr(r, "Referrer-Policy", "no-referrer");
        return httpd_resp_sendstr(r, "Opening service");
    }
    if (r->method == HTTP_GET && (!own || (strcmp(r->uri, "/") && strcmp(r->uri, "/status") &&
        strcmp(r->uri, "/services") && !api))) {
        httpd_resp_set_status(r, "302 Found");
        httpd_resp_set_hdr(r, "Location", PORTAL_URL);
        return httpd_resp_sendstr(r, "Open " PORTAL_URL);
    }
    if (r->method == HTTP_GET && api) {
        httpd_resp_set_type(r, "application/captive+json");
        unsigned remaining = gate_remaining_seconds(ip);
        if (!remaining)
            return httpd_resp_sendstr(r, "{\"captive\":true,\"user-portal-url\":\"" PORTAL_URL "\"}");
        if (shop_config->venue_url[0]) {
            char status[512];
            int n = snprintf(status, sizeof status,
                             "{\"captive\":false,\"venue-info-url\":\"%s\","
                             "\"seconds-remaining\":%u}", shop_config->venue_url, remaining);
            if (n < 0 || (size_t)n >= sizeof status)
                return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid portal status");
            return httpd_resp_send(r, status, n);
        }
        return httpd_resp_sendstr(r, "{\"captive\":false}");
    }
    if (r->method == HTTP_GET && !strcmp(r->uri, "/")) {
#ifdef SHOP_CAPPORT_TEST
        if (!test_tls) {
            httpd_resp_set_status(r, "302 Found");
            httpd_resp_set_hdr(r, "Location", TEST_PORTAL_ORIGIN "/");
            return httpd_resp_sendstr(r, "Open " TEST_PORTAL_ORIGIN "/");
        }
#endif
        httpd_resp_set_type(r, "text/html; charset=utf-8");
        return httpd_resp_sendstr(r, page);
    }
    if (r->method == HTTP_GET && !strcmp(r->uri, "/services")) return send_services(r, ip);
    unsigned left = gate_remaining_seconds(ip);
    if (r->method == HTTP_POST && !strcmp(r->uri, "/redeem")) {
        char code[33];
        if (!own || r->content_len < 6 || r->content_len > 32 ||
            httpd_req_get_hdr_value_str(r, "X-Shop", host, sizeof host) != ESP_OK || strcmp(host, "1"))
            return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "Invalid request");
        size_t count = 0;
        while (count < (size_t)r->content_len) {
            int n = httpd_req_recv(r, code + count, (size_t)r->content_len - count);
            if (n <= 0) return ESP_FAIL;
            count += (size_t)n;
        }
        code[count] = 0;
        if (strlen(code) != count) return ESP_FAIL;
        int result = online() ? gate_redeem(ip, code, &left) : 503;
        if (result != 200) {
            httpd_resp_set_status(r, result == 429 ? "429 Too Many Requests" :
                result == 503 ? "503 Service Unavailable" : "403 Forbidden");
            return httpd_resp_sendstr(r, "Denied");
        }
    }
    char json[512];
    if (shop_config->venue_url[0]) {
        snprintf(json, sizeof json,
                 "{\"seconds\":%u,\"uplink\":%s,\"venueUrl\":\"%s\"}",
                 left, online() ? "true" : "false", shop_config->venue_url);
    } else {
        snprintf(json, sizeof json, "{\"seconds\":%u,\"uplink\":%s}",
                 left, online() ? "true" : "false");
    }
    httpd_resp_set_type(r, "application/json; charset=utf-8");
    return httpd_resp_sendstr(r, json);
}

void start_web(shop_config_t *config)
{
    shop_config = config;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets = 14;
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    httpd_handle_t server;
    ESP_ERROR_CHECK(httpd_start(&server, &cfg));
    httpd_uri_t get = {.uri = "/*", .method = HTTP_GET, .handler = handle};
    httpd_uri_t post = {.uri = "/*", .method = HTTP_POST, .handler = handle};
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &get));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &post));
#ifdef SHOP_CAPPORT_TEST
    start_test_https(&get, &post, cfg.ctrl_port + 1);
#endif
}
