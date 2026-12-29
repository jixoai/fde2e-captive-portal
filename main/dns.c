#include "portal.h"
#include "dns_wire.h"
#ifdef SHOP_CAPPORT_TEST
#include <strings.h>
#endif
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_random.h"
#include "esp_timer.h"

typedef struct {
    struct sockaddr_in peer;
    int64_t until;
    uint16_t key,original;
    uint8_t question[260];
    size_t length;
} pending_t;

static void server(void *arg)
{
    static pending_t queue[32];
    static uint8_t b[1500];
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(53),.sin_addr.s_addr=htonl(GATEWAY)};
    int local=socket(AF_INET,SOCK_DGRAM,0);
    ESP_ERROR_CHECK(local>=0 && bind(local,(void*)&addr,sizeof addr)==0 ? ESP_OK:ESP_FAIL);
    int remote=-1;
    uint32_t last=0;
    for (;;) {
        esp_netif_dns_info_t dns={0};
        if (online()) esp_netif_get_dns_info(sta,ESP_NETIF_DNS_MAIN,&dns);
        uint32_t resolver=dns.ip.u_addr.ip4.addr;
        if (remote>=0 && resolver!=last) {
            close(remote);
            remote=-1;
            memset(queue,0,sizeof queue);
        }
        if (remote<0 && resolver && (ntohl(resolver)>>8)!=(GATEWAY>>8)) {
            addr.sin_addr.s_addr=resolver;
            remote=socket(AF_INET,SOCK_DGRAM,0);
            if (remote>=0 && connect(remote,(void*)&addr,sizeof addr)<0) {
                close(remote);
                remote=-1;
            }
            last=resolver;
        }
        fd_set set;
        FD_ZERO(&set);
        FD_SET(local,&set);
        if (remote>=0) FD_SET(remote,&set);
        struct timeval tv={.tv_usec=500000};
        if (select(1+(local>remote?local:remote),&set,NULL,NULL,&tv)<=0) continue;
        int64_t now=esp_timer_get_time();
        if (remote>=0 && FD_ISSET(remote,&set)) {
            int n=recv(remote,b,sizeof b,0);
            if (n>=17 && (b[2]&128) && !b[4] && b[5]==1) {
                uint16_t key;
                memcpy(&key,b,2);
                pending_t *p=&queue[key%32];
                if (p->until>now && key==p->key && n>=12+p->length &&
                    !memcmp(b+12,p->question,p->length) && gate_remaining_seconds(p->peer.sin_addr.s_addr)) {
                    memcpy(b,&p->original,2);
                    sendto(local,b,n,0,(void*)&p->peer,sizeof p->peer);
                    p->until=0;
                }
            }
        }
        if (!FD_ISSET(local,&set)) continue;
        struct sockaddr_in peer;
        socklen_t len=sizeof peer;
        int n=recvfrom(local,b,sizeof b,0,(void*)&peer,&len);
        if (n<=0 || n>=sizeof b) continue;
        size_t end=question_end(b,n);
        if (!end) continue;
#ifdef SHOP_CAPPORT_TEST
        // Keep this one test name local even after internet access is granted.
        static const char test_name[] = "\006portal\004test";
        bool local_name = end == 12 + sizeof(test_name) + 4 &&
            !strncasecmp((const char *)b + 12, test_name, sizeof(test_name));
#else
        const bool local_name = false;
#endif
        if (local_name || !gate_remaining_seconds(peer.sin_addr.s_addr)) {
            size_t out=captive_reply(b,n,sizeof b);
            if (out) sendto(local,b,out,0,(void*)&peer,len);
            continue;
        }
        if (remote<0) continue;
        uint16_t key=esp_random();
        for (int k=0;k<32;k++,key++) {
            pending_t *p=&queue[key%32];
            if (p->until>now) continue;
            p->peer=peer;
            p->until=now+3*SECOND;
            p->length=end-12;
            memcpy(p->question,b+12,p->length);
            p->key=key;
            memcpy(&p->original,b,2);
            memcpy(b,&key,2);
            send(remote,b,n,0);
            break;
        }
    }
}

void start_dns(void)
{
    ESP_ERROR_CHECK(xTaskCreate(server,"guest_dns",4096,NULL,5,NULL)==pdPASS?ESP_OK:ESP_FAIL);
}
