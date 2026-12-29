#include "gate.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/def.h"
#include "lwip/etharp.h"
#include "lwip/ethip6.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip4.h"
#include "lwip/prot/ip.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/ethernet.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/udp.h"
#include "lwip/prot/tcp.h"
#include "freertos/FreeRTOS.h"
#include "esp_netif_net_stack.h"

#include "policy.h"


static lease_t clients[GUEST_CAPACITY];
static struct netif *ap_if;
static esp_netif_t *ap_handle;
static const shop_config_t *shop_config;
static netif_linkoutput_fn ap_linkoutput;
static uint32_t upstream_ip;
static uint32_t upstream_mask;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

static uint16_t read_be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static bool same_mac(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 6) == 0;
}

void gate_init(esp_netif_t *ap_netif, esp_netif_t *sta_netif, const shop_config_t *config)
{
    ap_handle = ap_netif;
    shop_config = config;
    (void)sta_netif;
}

static err_t filtered_linkoutput(struct netif *netif, struct pbuf *p);

esp_err_t gate_start(void)
{
    ap_if = esp_netif_get_netif_impl(ap_handle);
    if (!ap_if || !ap_if->linkoutput) return ESP_FAIL;
    ap_linkoutput = ap_if->linkoutput;
    ap_if->linkoutput = filtered_linkoutput;
    return ESP_OK;
}

void gate_update_upstream(const esp_netif_ip_info_t *ip_info)
{
    portENTER_CRITICAL(&lock);
    if (ip_info) {
        upstream_ip = lwip_ntohl(ip_info->ip.addr);
        upstream_mask = lwip_ntohl(ip_info->netmask.addr);
    } else {
        upstream_ip = 0;
        upstream_mask = 0;
    }
    portEXIT_CRITICAL(&lock);
}

void gate_register_client(const uint8_t mac[6], uint32_t ip_network_order)
{
    uint32_t ip = lwip_ntohl(ip_network_order);
    portENTER_CRITICAL(&lock);
    lease_t *slot = NULL;
    for (size_t i = 0; i < GUEST_CAPACITY; ++i) {
        if (clients[i].ip == ip && same_mac(clients[i].mac, mac)) {
            portEXIT_CRITICAL(&lock);
            return;
        }
        if (clients[i].ip && (clients[i].ip == ip || same_mac(clients[i].mac, mac))) {
            memset(&clients[i], 0, sizeof(clients[i]));
        }
        if (!clients[i].ip) slot = &clients[i];
    }
    if (slot && ip) {
        slot->ip = ip;
        memcpy(slot->mac, mac, 6);
    }
    portEXIT_CRITICAL(&lock);
}

void gate_remove_client(const uint8_t mac[6])
{
    portENTER_CRITICAL(&lock);
    for (size_t i = 0; i < GUEST_CAPACITY; ++i) {
        if (clients[i].ip && same_mac(clients[i].mac, mac)) {
            memset(&clients[i], 0, sizeof(clients[i]));
        }
    }
    portEXIT_CRITICAL(&lock);
}

bool gate_client_authorized(uint32_t ip_network_order, const uint8_t mac[6])
{
    uint32_t ip = lwip_ntohl(ip_network_order);
    bool allowed = false;
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&lock);
    for (size_t i = 0; i < GUEST_CAPACITY; ++i) {
        if (clients[i].ip == ip && same_mac(clients[i].mac, mac)) {
            allowed = active(&clients[i], now);
            break;
        }
    }
    portEXIT_CRITICAL(&lock);
    return allowed;
}

bool gate_client_registered(uint32_t ip_network_order, const uint8_t mac[6])
{
    uint32_t ip = lwip_ntohl(ip_network_order);
    bool registered = false;
    portENTER_CRITICAL(&lock);
    for (size_t i = 0; i < GUEST_CAPACITY; ++i) {
        if (clients[i].ip == ip && same_mac(clients[i].mac, mac)) {
            registered = true;
            break;
        }
    }
    portEXIT_CRITICAL(&lock);
    return registered;
}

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

int gate_redeem(uint32_t ip_network_order, const char *code, unsigned *remaining_seconds)
{
    uint32_t ip = lwip_ntohl(ip_network_order);
    int64_t now = esp_timer_get_time();
    int result = 403;
    portENTER_CRITICAL(&lock);
    lease_t *client = NULL;
    for (size_t i = 0; i < GUEST_CAPACITY; ++i) {
        if (clients[i].ip == ip) {
            client = &clients[i];
            break;
        }
    }
    if (client) {
        bool correct = shop_config && constant_time_equal(code, shop_config->voucher);
        result = redeem(client, correct, now, shop_config ? shop_config->session_minutes : 0);
        if (remaining_seconds) {
            *remaining_seconds = result == 200 ? shop_config->session_minutes * 60 :
                active(client, now) ? (unsigned)((client->expires - now) / SECOND) : 0;
        }
    }
    portEXIT_CRITICAL(&lock);
    return result;
}

unsigned gate_remaining_seconds(uint32_t ip_network_order)
{
    uint32_t ip = lwip_ntohl(ip_network_order);
    int64_t now = esp_timer_get_time();
    unsigned remaining = 0;
    portENTER_CRITICAL(&lock);
    for (size_t i = 0; i < GUEST_CAPACITY; ++i) {
        if (clients[i].ip == ip && active(&clients[i], now)) {
            remaining = (unsigned)((clients[i].expires - now) / SECOND);
            break;
        }
    }
    portEXIT_CRITICAL(&lock);
    return remaining;
}

static bool portal_web_port(uint16_t port)
{
#ifdef SHOP_CAPPORT_TEST
    if (port == 443) return true;
#endif
    return port == 80;
}

static bool local_portal_packet(const uint8_t *frame, size_t frame_len,
                                uint32_t src_ip, uint32_t dst_ip,
                                const uint8_t mac[6], uint8_t proto,
                                size_t ihl, uint16_t frag)
{
    if (frag & 0x3fff) return false;
    size_t l4 = SIZEOF_ETH_HDR + ihl;
    if (proto == IP_PROTO_UDP && frame_len >= l4 + 8) {
        uint16_t src_port = read_be16(frame + l4);
        uint16_t dst_port = read_be16(frame + l4 + 2);
        if (src_port == 68 && dst_port == 67 &&
            (dst_ip == 0xffffffffu || dst_ip == GATEWAY)) return true;
        if (dst_ip == GATEWAY && src_ip &&
            gate_client_registered(htonl(src_ip), mac) && dst_port == 53) return true;
    }
    if (proto == IP_PROTO_TCP && frame_len >= l4 + 20) {
        uint16_t dst_port = read_be16(frame + l4 + 2);
        if (dst_ip == GATEWAY && src_ip &&
            gate_client_registered(htonl(src_ip), mac) && portal_web_port(dst_port)) return true;
    }
    return false;
}

static bool guest_ipv4_allowed(const uint8_t *frame, size_t frame_len)
{
    if (frame_len < SIZEOF_ETH_HDR + sizeof(struct ip_hdr)) return false;
    const uint8_t *ip = frame + SIZEOF_ETH_HDR;
    unsigned version = ip[0] >> 4;
    size_t ihl = (ip[0] & 0x0f) * 4u;
    if (version != 4 || ihl < sizeof(struct ip_hdr) ||
        frame_len < SIZEOF_ETH_HDR + ihl) return false;

    uint32_t src_ip = read_be32(ip + 12);
    uint32_t dst_ip = read_be32(ip + 16);
    uint8_t proto = ip[9];
    uint16_t frag = read_be16(ip + 6);
    uint8_t mac[6];
    memcpy(mac, frame + 6, sizeof(mac));
    int64_t now = esp_timer_get_time();

    bool authorized = false;
    uint32_t wan_ip, wan_mask;
    portENTER_CRITICAL(&lock);
    for (size_t i = 0; i < GUEST_CAPACITY; ++i) {
        if (clients[i].ip == src_ip && same_mac(clients[i].mac, mac)) {
            authorized = active(&clients[i], now);
            break;
        }
    }
    wan_ip = upstream_ip;
    wan_mask = upstream_mask;
    portEXIT_CRITICAL(&lock);

    if (authorized && dst_ip != 0xffffffffu) {
        if (dst_ip == GATEWAY) return true;
        return public_ip(dst_ip, wan_ip, wan_mask);
    }
    return local_portal_packet(frame, frame_len, src_ip, dst_ip, mac, proto, ihl, frag);
}

static bool guest_response_allowed(const uint8_t *frame, size_t frame_len)
{
    if (frame_len < SIZEOF_ETH_HDR) return false;
    uint16_t type = read_be16(frame + 12);
    if (type == ETHTYPE_ARP) return true;
    if (type != ETHTYPE_IP || frame_len < SIZEOF_ETH_HDR + sizeof(struct ip_hdr)) return false;

    const uint8_t *ip = frame + SIZEOF_ETH_HDR;
    size_t ihl = (ip[0] & 0x0f) * 4u;
    if ((ip[0] >> 4) != 4 || ihl < sizeof(struct ip_hdr) ||
        frame_len < SIZEOF_ETH_HDR + ihl) return false;
    uint32_t src_ip = read_be32(ip + 12);
    uint32_t dst_ip = read_be32(ip + 16);
    uint8_t proto = ip[9];
    uint16_t frag = read_be16(ip + 6);
    const uint8_t *dst_mac = frame;
    size_t l4 = SIZEOF_ETH_HDR + ihl;

    if (src_ip == GATEWAY && !(frag & 0x3fff) && proto == IP_PROTO_UDP && frame_len >= l4 + 8) {
        uint16_t src_port = read_be16(frame + l4);
        uint16_t dst_port = read_be16(frame + l4 + 2);
        if (src_port == 67 && dst_port == 68) return true;
        if (src_port == 53 && gate_client_registered(htonl(dst_ip), dst_mac)) return true;
    }
    if (src_ip == GATEWAY && !(frag & 0x3fff) && proto == IP_PROTO_TCP && frame_len >= l4 + 20 &&
        portal_web_port(read_be16(frame + l4)) && gate_client_registered(htonl(dst_ip), dst_mac)) return true;

    return gate_client_authorized(htonl(dst_ip), dst_mac);
}

static err_t filtered_linkoutput(struct netif *netif, struct pbuf *p)
{
    if (!p || !ap_linkoutput) return ERR_OK;
    uint8_t frame[SIZEOF_ETH_HDR + 60 + 20];
    size_t n = p->tot_len < sizeof(frame) ? p->tot_len : sizeof(frame);
    if (pbuf_copy_partial(p, frame, n, 0) != n || !guest_response_allowed(frame, n)) return ERR_OK;
    return ap_linkoutput(netif, p);
}

err_t __real_ethernet_input(struct pbuf *p, struct netif *inp);

err_t __wrap_ethernet_input(struct pbuf *p, struct netif *inp)
{
    if (!p || !inp || !ap_if || inp != ap_if) {
        return __real_ethernet_input(p, inp);
    }
    uint8_t frame[SIZEOF_ETH_HDR + 60 + 20];
    size_t n = p->tot_len < sizeof(frame) ? p->tot_len : sizeof(frame);
    if (pbuf_copy_partial(p, frame, n, 0) != n || n < SIZEOF_ETH_HDR) {
        pbuf_free(p);
        return ERR_OK;
    }
    uint16_t type = read_be16(frame + 12);
    if (type == ETHTYPE_ARP) return __real_ethernet_input(p, inp);
    if (type == ETHTYPE_IP && guest_ipv4_allowed(frame, n)) {
        return __real_ethernet_input(p, inp);
    }
    pbuf_free(p);
    return ERR_OK;
}

/* Keep STA traffic and the portal server separate from guest forwarding. */
_Static_assert(sizeof(uint32_t) == 4, "IPv4 addresses must be 32-bit");
