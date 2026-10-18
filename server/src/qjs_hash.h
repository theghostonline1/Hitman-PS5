// Self-contained MD5 / SHA-1 / SHA-256 + HMAC for the QuickJS host (no OpenSSL on the payload).
#pragma once
#include <stdint.h>
#include <string.h>

// ---- MD5 -------------------------------------------------------------------------------------
typedef struct { uint32_t a, b, c, d; uint64_t len; uint8_t buf[64]; size_t n; } md5_ctx;
static void md5_block(md5_ctx *c, const uint8_t *p) {
  static const uint32_t K[64] = {
      0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
      0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
      0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
      0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
      0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
      0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
      0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
      0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
  static const uint8_t S[64] = {7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
      4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
  uint32_t M[16];
  for (int i = 0; i < 16; i++) M[i] = p[i*4] | (p[i*4+1]<<8) | (p[i*4+2]<<16) | ((uint32_t)p[i*4+3]<<24);
  uint32_t A=c->a,B=c->b,C=c->c,D=c->d;
  for (int i = 0; i < 64; i++) {
    uint32_t F; int g;
    if (i<16){F=(B&C)|(~B&D);g=i;} else if (i<32){F=(D&B)|(~D&C);g=(5*i+1)&15;}
    else if (i<48){F=B^C^D;g=(3*i+5)&15;} else {F=C^(B|~D);g=(7*i)&15;}
    F=F+A+K[i]+M[g]; A=D; D=C; C=B; B=B+((F<<S[i])|(F>>(32-S[i])));
  }
  c->a+=A; c->b+=B; c->c+=C; c->d+=D;
}
static void md5_init(md5_ctx *c){c->a=0x67452301;c->b=0xefcdab89;c->c=0x98badcfe;c->d=0x10325476;c->len=0;c->n=0;}
static void md5_update(md5_ctx *c, const uint8_t *d, size_t n){c->len+=n;while(n){size_t t=64-c->n;if(t>n)t=n;memcpy(c->buf+c->n,d,t);c->n+=t;d+=t;n-=t;if(c->n==64){md5_block(c,c->buf);c->n=0;}}}
static void md5_final(md5_ctx *c, uint8_t out[16]){uint64_t bits=c->len*8;uint8_t pad=0x80;md5_update(c,&pad,1);uint8_t z=0;while(c->n!=56)md5_update(c,&z,1);uint8_t L[8];for(int i=0;i<8;i++)L[i]=(bits>>(8*i))&0xff;md5_update(c,L,8);for(int i=0;i<4;i++){out[i]=(c->a>>(8*i))&0xff;out[4+i]=(c->b>>(8*i))&0xff;out[8+i]=(c->c>>(8*i))&0xff;out[12+i]=(c->d>>(8*i))&0xff;}}

// ---- SHA-1 -----------------------------------------------------------------------------------
typedef struct { uint32_t h[5]; uint64_t len; uint8_t buf[64]; size_t n; } sha1_ctx;
static void sha1_block(sha1_ctx *c, const uint8_t *p){uint32_t w[80];for(int i=0;i<16;i++)w[i]=(p[i*4]<<24)|(p[i*4+1]<<16)|(p[i*4+2]<<8)|p[i*4+3];for(int i=16;i<80;i++){uint32_t v=w[i-3]^w[i-8]^w[i-14]^w[i-16];w[i]=(v<<1)|(v>>31);}uint32_t a=c->h[0],b=c->h[1],cc=c->h[2],d=c->h[3],e=c->h[4];for(int i=0;i<80;i++){uint32_t f,k;if(i<20){f=(b&cc)|(~b&d);k=0x5a827999;}else if(i<40){f=b^cc^d;k=0x6ed9eba1;}else if(i<60){f=(b&cc)|(b&d)|(cc&d);k=0x8f1bbcdc;}else{f=b^cc^d;k=0xca62c1d6;}uint32_t t=((a<<5)|(a>>27))+f+e+k+w[i];e=d;d=cc;cc=(b<<30)|(b>>2);b=a;a=t;}c->h[0]+=a;c->h[1]+=b;c->h[2]+=cc;c->h[3]+=d;c->h[4]+=e;}
static void sha1_init(sha1_ctx *c){c->h[0]=0x67452301;c->h[1]=0xefcdab89;c->h[2]=0x98badcfe;c->h[3]=0x10325476;c->h[4]=0xc3d2e1f0;c->len=0;c->n=0;}
static void sha1_update(sha1_ctx *c,const uint8_t *d,size_t n){c->len+=n;while(n){size_t t=64-c->n;if(t>n)t=n;memcpy(c->buf+c->n,d,t);c->n+=t;d+=t;n-=t;if(c->n==64){sha1_block(c,c->buf);c->n=0;}}}
static void sha1_final(sha1_ctx *c,uint8_t out[20]){uint64_t bits=c->len*8;uint8_t pad=0x80;sha1_update(c,&pad,1);uint8_t z=0;while(c->n!=56)sha1_update(c,&z,1);uint8_t L[8];for(int i=0;i<8;i++)L[i]=(bits>>(56-8*i))&0xff;sha1_update(c,L,8);for(int i=0;i<5;i++){out[i*4]=(c->h[i]>>24)&0xff;out[i*4+1]=(c->h[i]>>16)&0xff;out[i*4+2]=(c->h[i]>>8)&0xff;out[i*4+3]=c->h[i]&0xff;}}

// ---- SHA-256 ---------------------------------------------------------------------------------
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; } sha256_ctx;
static void sha256_block(sha256_ctx *c, const uint8_t *p){
  static const uint32_t K[64]={0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
  uint32_t w[64];for(int i=0;i<16;i++)w[i]=(p[i*4]<<24)|(p[i*4+1]<<16)|(p[i*4+2]<<8)|p[i*4+3];
  for(int i=16;i<64;i++){uint32_t s0=((w[i-15]>>7)|(w[i-15]<<25))^((w[i-15]>>18)|(w[i-15]<<14))^(w[i-15]>>3);uint32_t s1=((w[i-2]>>17)|(w[i-2]<<15))^((w[i-2]>>19)|(w[i-2]<<13))^(w[i-2]>>10);w[i]=w[i-16]+s0+w[i-7]+s1;}
  uint32_t a=c->h[0],b=c->h[1],cc=c->h[2],d=c->h[3],e=c->h[4],f=c->h[5],g=c->h[6],hh=c->h[7];
  for(int i=0;i<64;i++){uint32_t S1=((e>>6)|(e<<26))^((e>>11)|(e<<21))^((e>>25)|(e<<7));uint32_t ch=(e&f)^(~e&g);uint32_t t1=hh+S1+ch+K[i]+w[i];uint32_t S0=((a>>2)|(a<<30))^((a>>13)|(a<<19))^((a>>22)|(a<<10));uint32_t maj=(a&b)^(a&cc)^(b&cc);uint32_t t2=S0+maj;hh=g;g=f;f=e;e=d+t1;d=cc;cc=b;b=a;a=t1+t2;}
  c->h[0]+=a;c->h[1]+=b;c->h[2]+=cc;c->h[3]+=d;c->h[4]+=e;c->h[5]+=f;c->h[6]+=g;c->h[7]+=hh;}
static void sha256_init(sha256_ctx *c){c->h[0]=0x6a09e667;c->h[1]=0xbb67ae85;c->h[2]=0x3c6ef372;c->h[3]=0xa54ff53a;c->h[4]=0x510e527f;c->h[5]=0x9b05688c;c->h[6]=0x1f83d9ab;c->h[7]=0x5be0cd19;c->len=0;c->n=0;}
static void sha256_update(sha256_ctx *c,const uint8_t *d,size_t n){c->len+=n;while(n){size_t t=64-c->n;if(t>n)t=n;memcpy(c->buf+c->n,d,t);c->n+=t;d+=t;n-=t;if(c->n==64){sha256_block(c,c->buf);c->n=0;}}}
static void sha256_final(sha256_ctx *c,uint8_t out[32]){uint64_t bits=c->len*8;uint8_t pad=0x80;sha256_update(c,&pad,1);uint8_t z=0;while(c->n!=56)sha256_update(c,&z,1);uint8_t L[8];for(int i=0;i<8;i++)L[i]=(bits>>(56-8*i))&0xff;sha256_update(c,L,8);for(int i=0;i<8;i++){out[i*4]=(c->h[i]>>24)&0xff;out[i*4+1]=(c->h[i]>>16)&0xff;out[i*4+2]=(c->h[i]>>8)&0xff;out[i*4+3]=c->h[i]&0xff;}}

// ---- dispatch + HMAC -------------------------------------------------------------------------
static inline int qjs_hash(const char *algo, const uint8_t *data, size_t n, uint8_t *out, size_t *outn) {
  if (!strcmp(algo, "md5")) { md5_ctx c; md5_init(&c); md5_update(&c, data, n); md5_final(&c, out); *outn = 16; return 1; }
  if (!strcmp(algo, "sha1")) { sha1_ctx c; sha1_init(&c); sha1_update(&c, data, n); sha1_final(&c, out); *outn = 20; return 1; }
  if (!strcmp(algo, "sha256")) { sha256_ctx c; sha256_init(&c); sha256_update(&c, data, n); sha256_final(&c, out); *outn = 32; return 1; }
  *outn = 0; return 0;
}
static inline int qjs_hmac(const char *algo, const uint8_t *key, size_t kn, const uint8_t *data, size_t dn, uint8_t *out, size_t *outn) {
  size_t block = 64, hn;
  uint8_t k[64], ipad[64], opad[64], kh[32], inner[32];
  if (kn > block) { if (!qjs_hash(algo, key, kn, kh, &hn)) { *outn = 0; return 0; } memcpy(k, kh, hn); memset(k + hn, 0, block - hn); }
  else { memcpy(k, key, kn); memset(k + kn, 0, block - kn); }
  for (size_t i = 0; i < block; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }
  // inner = H(ipad || data)
  if (!strcmp(algo, "sha256")) { sha256_ctx c; sha256_init(&c); sha256_update(&c, ipad, block); sha256_update(&c, data, dn); sha256_final(&c, inner); hn = 32; }
  else if (!strcmp(algo, "sha1")) { sha1_ctx c; sha1_init(&c); sha1_update(&c, ipad, block); sha1_update(&c, data, dn); sha1_final(&c, inner); hn = 20; }
  else if (!strcmp(algo, "md5")) { md5_ctx c; md5_init(&c); md5_update(&c, ipad, block); md5_update(&c, data, dn); md5_final(&c, inner); hn = 16; }
  else { *outn = 0; return 0; }
  // out = H(opad || inner)
  if (!strcmp(algo, "sha256")) { sha256_ctx c; sha256_init(&c); sha256_update(&c, opad, block); sha256_update(&c, inner, hn); sha256_final(&c, out); *outn = 32; }
  else if (!strcmp(algo, "sha1")) { sha1_ctx c; sha1_init(&c); sha1_update(&c, opad, block); sha1_update(&c, inner, hn); sha1_final(&c, out); *outn = 20; }
  else { md5_ctx c; md5_init(&c); md5_update(&c, opad, block); md5_update(&c, inner, hn); md5_final(&c, out); *outn = 16; }
  return 1;
}
