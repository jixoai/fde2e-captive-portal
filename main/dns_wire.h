#pragma once
#include <stdint.h>
#include <string.h>
// Single uncompressed IN question. Discard EDNS additions in captive responses.
static inline size_t question_end(const uint8_t *b, size_t n)
{
    if (n<17 || (b[2]&0xf8) || b[4] || b[5]!=1 || b[6] || b[7] || b[8] || b[9]) return 0;
    size_t i=12;
    while (i<n && b[i]) {
        if (b[i]>63) return 0;
        i+=1+b[i];
    }
    if (i>266 || i+5>n || b[i+3] || b[i+4]!=1) return 0;
    return i+5;
}
static inline size_t captive_reply(uint8_t *b, size_t n, size_t cap)
{
    size_t q=question_end(b,n);
    if (!q || q+16>cap) return 0;
    b[2]=0x80|(b[2]&1);
    b[3]=0x80;
    b[10]=b[11]=0;
    if (b[q-4] || b[q-3]!=1) return q;
    const uint8_t answer[]={192,12,0,1,0,1,0,0,0,0,0,4,192,168,50,1};
    b[7]=1;
    memcpy(b+q,answer,sizeof answer);
    return q+sizeof answer;
}
