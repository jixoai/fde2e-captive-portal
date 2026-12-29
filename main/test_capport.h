#pragma once

#include "esp_https_server.h"
#include "portal-test.h"

// Serve only the public DER certificate. The guest can download it before login.
#define TEST_CA_PATH "/Portal-Test-CA.cer"

static esp_err_t send_test_ca(httpd_req_t *r)
{
    extern const char ca_start[] asm("_binary_portal_test_ca_start");
    extern const char ca_end[] asm("_binary_portal_test_ca_end");
    httpd_resp_set_type(r, "application/x-x509-ca-cert");
    return httpd_resp_send(r, ca_start, ca_end - ca_start);
}

// This handler is reachable only on the guest interface, over TLS.
static esp_err_t send_test_capport(httpd_req_t *r, uint32_t ip)
{
    unsigned left = online() ? gate_remaining_seconds(ip) : 0;
    httpd_resp_set_type(r, "application/captive+json");
    ESP_LOGI("shop_test", "CAPPORT GET captive=%s", left ? "false" : "true");
    if (!left) {
        return httpd_resp_sendstr(r, "{\"captive\":true,\"user-portal-url\":\""
                                   TEST_PORTAL_ORIGIN "/\"}");
    }
    char json[512];
    int n;
    if (!shop_config->venue_url[0]) {
        n = snprintf(json, sizeof json,
                     "{\"captive\":false,\"seconds-remaining\":%u}", left);
        if (n < 0 || (size_t)n >= sizeof json)
            return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid portal status");
        return httpd_resp_send(r, json, n);
    }
    n = snprintf(json, sizeof json,
                 "{\"captive\":false,\"user-portal-url\":\"" TEST_PORTAL_ORIGIN "/\","
                 "\"venue-info-url\":\"%s\",\"seconds-remaining\":%u}",
                 shop_config->venue_url, left);
    if (n < 0 || (size_t)n >= sizeof json)
        return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "Invalid portal status");
    return httpd_resp_send(r, json, n);
}

static void start_test_https(const httpd_uri_t *get, const httpd_uri_t *post, uint16_t ctrl_port)
{
    httpd_ssl_config_t cfg = HTTPD_SSL_CONFIG_DEFAULT();
    cfg.httpd.ctrl_port = ctrl_port;
    cfg.httpd.uri_match_fn = httpd_uri_match_wildcard;
    cfg.httpd.lru_purge_enable = true;
    cfg.httpd.max_open_sockets = 3;
    cfg.httpd.stack_size = 12288;
    cfg.servercert = test_server_cert;
    cfg.servercert_len = sizeof test_server_cert;
    cfg.prvtkey_pem = test_server_key;
    cfg.prvtkey_len = sizeof test_server_key;
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_ssl_start(&server, &cfg));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, get));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, post));
    ESP_LOGI("shop_test", "Test CAPPORT ready at " PORTAL_API_URL);
}
