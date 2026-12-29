/* Host-test shim: minimal mbedtls_md HMAC-SHA256 API (reference implementation). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef enum { MBEDTLS_MD_SHA256 = 6 } mbedtls_md_type_t;
typedef struct { int dummy; } mbedtls_md_info_t;

static const mbedtls_md_info_t s_sha256_info = { 0 };
static inline const mbedtls_md_info_t *mbedtls_md_info_from_type(mbedtls_md_type_t t)
{
    return t == MBEDTLS_MD_SHA256 ? &s_sha256_info : NULL;
}

typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; } shim_sha256_t;

static const uint32_t K256[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define ROR(x,n) (((x)>>(n))|((x)<<(32-(n))))
static inline void shim_blk(shim_sha256_t *s, const uint8_t *p)
{
    uint32_t w[64], a,b,c,d,e,f,g,h;
    for (int i=0;i<16;i++) w[i]=(uint32_t)p[4*i]<<24|(uint32_t)p[4*i+1]<<16|(uint32_t)p[4*i+2]<<8|p[4*i+3];
    for (int i=16;i<64;i++){uint32_t s0=ROR(w[i-15],7)^ROR(w[i-15],18)^(w[i-15]>>3);
        uint32_t s1=ROR(w[i-2],17)^ROR(w[i-2],19)^(w[i-2]>>10); w[i]=w[i-16]+s0+w[i-7]+s1;}
    a=s->h[0];b=s->h[1];c=s->h[2];d=s->h[3];e=s->h[4];f=s->h[5];g=s->h[6];h=s->h[7];
    for (int i=0;i<64;i++){uint32_t t1=h+(ROR(e,6)^ROR(e,11)^ROR(e,25))+((e&f)^(~e&g))+K256[i]+w[i];
        uint32_t t2=(ROR(a,2)^ROR(a,13)^ROR(a,22))+((a&b)^(a&c)^(b&c)); h=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;}
    s->h[0]+=a;s->h[1]+=b;s->h[2]+=c;s->h[3]+=d;s->h[4]+=e;s->h[5]+=f;s->h[6]+=g;s->h[7]+=h;
}
static inline void shim_init(shim_sha256_t *s){static const uint32_t iv[8]={0x6a09e667,0xbb67ae85,
    0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19}; memcpy(s->h,iv,32); s->len=0; s->n=0;}
static inline void shim_upd(shim_sha256_t *s,const uint8_t *p,size_t n){ while(n--){
    s->buf[s->n++]=*p++; if(s->n==64){shim_blk(s,s->buf); s->n=0;}}}
static inline void shim_fin(shim_sha256_t *s,uint8_t out[32]){ uint64_t bits=s->len*8; uint8_t z=0x80;
    shim_upd(s,&z,1); z=0; while(s->n!=56) shim_upd(s,&z,1);
    for(int i=7;i>=0;i--){uint8_t b=(uint8_t)(bits>>(8*i)); shim_upd(s,&b,1);}
    for(int i=0;i<8;i++){out[4*i]=s->h[i]>>24;out[4*i+1]=s->h[i]>>16;out[4*i+2]=s->h[i]>>8;out[4*i+3]=s->h[i];}}
static inline void shim_update(shim_sha256_t *s,const uint8_t *p,size_t n){ s->len+=n; shim_upd(s,p,n); }

static inline int mbedtls_md_hmac(const mbedtls_md_info_t *md, const unsigned char *key, size_t keylen,
                                  const unsigned char *in, size_t ilen, unsigned char *out)
{
    (void)md;
    uint8_t k[64] = {0}, ipad[64], opad[64], inner[32];
    shim_sha256_t s;
    if (keylen > 64) { shim_init(&s); shim_update(&s,key,keylen); shim_fin(&s,k); } else memcpy(k,key,keylen);
    for (int i=0;i<64;i++){ ipad[i]=k[i]^0x36; opad[i]=k[i]^0x5c; }
    shim_init(&s); shim_update(&s,ipad,64); shim_update(&s,in,ilen); shim_fin(&s,inner);
    shim_init(&s); shim_update(&s,opad,64); shim_update(&s,inner,32); shim_fin(&s,out);
    return 0;
}
