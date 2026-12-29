#include "portal.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <string.h>

static esp_netif_t *ap;
esp_netif_t *sta;
static EventGroupHandle_t flags;
static char portal_api_url[] = PORTAL_API_URL;
static shop_config_t config;
enum { READY=1, UP=2, RETRY=4 };

bool online(void) { return (xEventGroupGetBits(flags) & UP) != 0; }

static void events(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_AP_START) xEventGroupSetBits(flags, READY);
        if (id == WIFI_EVENT_AP_STADISCONNECTED)
            gate_remove_client(((wifi_event_ap_stadisconnected_t *)data)->mac);
        if (id == WIFI_EVENT_STA_DISCONNECTED) {
            gate_update_upstream(NULL);
            xEventGroupClearBits(flags, UP);
            xEventGroupSetBits(flags, RETRY);
        }
    } else if (id == IP_EVENT_AP_STAIPASSIGNED) {
        ip_event_ap_staipassigned_t *e = data;
        gate_register_client(e->mac, e->ip.addr);
    } else if (id == IP_EVENT_STA_GOT_IP) {
        esp_netif_ip_info_t *info = &((ip_event_got_ip_t *)data)->ip_info;
        uint32_t wan = ntohl(info->ip.addr);
        uint32_t mask = ntohl(info->netmask.addr);
        if ((wan & mask) == (GATEWAY & mask)) {
            ESP_LOGE("shop", "Uplink overlaps guest subnet. Forwarding disabled.");
            gate_update_upstream(NULL);
            xEventGroupClearBits(flags, UP);
            return;
        }
        gate_update_upstream(info);
        xEventGroupSetBits(flags, UP);
        ESP_LOGI("shop", "Uplink has IPv4");
        ESP_LOGI("shop", "Management http://" IPSTR "/fde2e (router LAN only)", IP2STR(&info->ip));
    } else if (id == IP_EVENT_STA_LOST_IP) {
        gate_update_upstream(NULL);
        xEventGroupClearBits(flags, UP);
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    if (shop_config_load(&config) != ESP_OK) {
        ESP_LOGE("shop", "Configuration is invalid. Check menuconfig > Shop portal or saved settings.");
        return;
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    flags=xEventGroupCreate();
    ap=esp_netif_create_default_wifi_ap();
    sta=esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(flags && ap && sta ? ESP_OK : ESP_FAIL);
    gate_init(ap,sta,&config);
    esp_netif_ip_info_t info={.ip.addr=htonl(GATEWAY),.gw.addr=htonl(GATEWAY),.netmask.addr=htonl(0xffffff00u)};
    ESP_ERROR_CHECK(esp_netif_dhcps_stop(ap));
    ESP_ERROR_CHECK(esp_netif_set_ip_info(ap,&info));
    uint8_t offer=1;
    ESP_ERROR_CHECK(esp_netif_dhcps_option(ap,ESP_NETIF_OP_SET,ESP_NETIF_DOMAIN_NAME_SERVER,&offer,sizeof offer));
    ESP_ERROR_CHECK(esp_netif_dhcps_option(ap,ESP_NETIF_OP_SET,ESP_NETIF_CAPTIVEPORTAL_URI,
                                           portal_api_url,sizeof(portal_api_url)-1));
    esp_netif_dns_info_t dns={.ip.type=ESP_IPADDR_TYPE_V4,.ip.u_addr.ip4.addr=htonl(GATEWAY)};
    ESP_ERROR_CHECK(esp_netif_set_dns_info(ap,ESP_NETIF_DNS_MAIN,&dns));
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,events,NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,ESP_EVENT_ANY_ID,events,NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    wifi_config_t guest={.ap={.ssid="",.password="",
        .ssid_len=strlen(config.guest_ssid),.authmode=WIFI_AUTH_WPA2_PSK,.max_connection=CAPACITY,.channel=1}};
    memcpy(guest.ap.ssid,config.guest_ssid,strlen(config.guest_ssid));
    memcpy(guest.ap.password,config.guest_password,strlen(config.guest_password));
    wifi_config_t router={.sta={.ssid="",.password="",
        .threshold.authmode=WIFI_AUTH_WPA2_PSK}};
    memcpy(router.sta.ssid,config.uplink_ssid,strlen(config.uplink_ssid));
    memcpy(router.sta.password,config.uplink_password,strlen(config.uplink_password));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP,&guest));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA,&router));
    ESP_ERROR_CHECK(esp_wifi_start());
    xEventGroupWaitBits(flags,READY,pdFALSE,pdTRUE,portMAX_DELAY);
    ESP_ERROR_CHECK(gate_start());
    esp_err_t dhcp=esp_netif_dhcps_start(ap);
    if (dhcp!=ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) ESP_ERROR_CHECK(dhcp);
    ESP_ERROR_CHECK(esp_netif_napt_enable(ap));
    start_dns();
    start_web(&config);
    ESP_LOGI("shop","Portal " PORTAL_URL);
    for (;;) {
        if (esp_wifi_connect()==ESP_OK)
            xEventGroupWaitBits(flags,RETRY,pdTRUE,pdTRUE,portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
