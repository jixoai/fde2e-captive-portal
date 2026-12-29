#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define CAPACITY 10
#define GATEWAY 0xc0a83201u
#define SECOND 1000000LL

typedef struct {
    uint8_t mac[6];
    uint32_t ip;  // host order, zero denotes a free slot
    int64_t expires, retry;
    unsigned failures;
} lease_t;

static inline lease_t *find_ip(lease_t *table, uint32_t ip)
{
    if (ip) for (int i=0; i<CAPACITY; i++)
        if (table[i].ip == ip) return table+i;
    return NULL;
}

static inline void assign(lease_t *table, uint32_t ip, const uint8_t *mac)
{
    lease_t *slot = NULL;
    for (int i=0; i<CAPACITY; i++) {
        lease_t *s = &table[i];
        if (!memcmp(s->mac, mac, 6) || (ip && s->ip == ip)) {
            if (ip && s->ip == ip && !memcmp(s->mac, mac, 6)) return;
            *s = (lease_t){0};
        }
        if (!s->ip) slot = s;
    }
    if (slot && ip) {
        slot->ip = ip;
        memcpy(slot->mac, mac, 6);
    }
}

static inline bool active(const lease_t *s, int64_t now)
{
    return s && s->expires > now;
}

static inline int redeem(lease_t *s, bool correct, int64_t now, unsigned minutes)
{
    if (!s) return 403;
    if (now < s->retry) return 429;
    if (!correct) {
        if (++s->failures >= 5) {
            s->failures = 0;
            s->retry = now + 30*SECOND;
        }
        return 403;
    }
    s->failures = 0;
    s->expires = now + minutes*60*SECOND;
    return 200;
}

static inline bool public_ip(uint32_t ip, uint32_t wan, uint32_t mask)
{
    unsigned a = ip >> 24, b = (ip >> 16) & 255;
    unsigned c = (ip >> 8) & 255;
    return wan && mask && ((ip ^ wan) & mask) && a && a < 224 &&
        a != 10 && a != 127 && !(a == 100 && b >= 64 && b < 128) &&
        !(a == 169 && b == 254) && !(a == 172 && b >= 16 && b <= 31) &&
        !(a == 192 && (b == 0 || b == 168)) &&
        !(a == 192 && b == 0 && c == 2) &&
        !(a == 192 && b == 88 && c == 99) &&
        !(a == 198 && (b == 18 || b == 19)) &&
        !(a == 198 && b == 51 && c == 100) &&
        !(a == 203 && b == 0 && c == 113);
}
