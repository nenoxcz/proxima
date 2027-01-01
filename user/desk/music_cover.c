// Bounded, allocation-free ID3 parsing. No external artwork, URLs or files.
#include "music_cover.h"
#include <stdint.h>
#include <string.h>

enum { MAX_IMAGE=3*1024*1024, MAX_EDGE=2048, MAX_TAG=16*1024*1024,
       MAX_FRAMES=1024, MAX_DESCRIPTION=4096 };

static unsigned be16(const uint8_t* p) { return (p[0]<<8)|p[1]; }
static uint32_t be32(const uint8_t* p) { return (be16(p)<<16)|be16(p+2); }

// ID3 stores some lengths as four 7-bit bytes. Reject high bits instead
// of stripping them and accidentally treating payload data as a new frame.
static uint32_t syncsafe(const uint8_t* p) {
    if ((p[0]|p[1]|p[2]|p[3])&0x80) return UINT32_MAX;
    return (p[0]<<21)|(p[1]<<14)|(p[2]<<7)|p[3];
}

static int dimensions(uint32_t w, uint32_t h) {
    return w && h && w<=MAX_EDGE && h<=MAX_EDGE;
}

static int png_ok(const uint8_t* p, size_t n) {
    if (n<33 || memcmp(p,"\211PNG\r\n\032\n",8) || be32(p+8)!=13 ||
        memcmp(p+12,"IHDR",4) || !dimensions(be32(p+16),be32(p+20))) return 0;
    int data=0;
    for (size_t i=33; n-i>=12; ) {
        uint32_t bytes=be32(p+i);
        const uint8_t* type=p+i+4;
        if (bytes>n-i-12 || !memcmp(type,"IHDR",4)) return 0;
        if (bytes && !memcmp(type,"IDAT",4)) data=1;
        if (!memcmp(type,"IEND",4)) return data && !bytes && n-i==12;
        i+=12+bytes;
    }
    return 0;
}

static int jpeg_ok(const uint8_t* p, size_t n) {
    if (n<4 || be16(p)!=0xffd8 || be16(p+n-2)!=0xffd9) return 0;
    // Inspect the actual image, skipping length-delimited EXIF thumbnails.
    int sof=0;
    for (size_t i=2; i<n; ) {
        if (p[i]!=0xff) return 0;
        while (i<n && p[i]==0xff) i++;
        if (n-i<3) return 0;
        unsigned marker=p[i++];
        unsigned len=be16(p+i);
        if (len<2 || len>n-i) return 0;
        if (marker==0xda) return sof && len>=8 && n-i>len+2;
        if (marker==0xc0 || marker==0xc1 || marker==0xc2) {
            if (sof || len<11 || p[i+2]!=8 ||
                !dimensions(be16(p+i+5),be16(p+i+3))) return 0;
            unsigned channels=p[i+7];
            if ((channels!=1 && channels!=3 && channels!=4) || len!=8+3*channels) return 0;
            sof=1;
        } else if (marker!=0xc4 && marker!=0xdb && marker!=0xdd && marker!=0xfe &&
                   (marker<0xe0 || marker>0xef)) return 0;
        i+=len;
    }
    return 0;
}

static int media_type(const uint8_t* p, size_t n) {
    char mime[12];
    if (!n || n>=sizeof mime) return 0;
    for (size_t i=0; i<n; i++) mime[i]=p[i]>='A' && p[i]<='Z' ? p[i]+32 : p[i];
    mime[n]=0;
    const char* sub=!strncmp(mime,"image/",6) ? mime+6 : mime;
    if (!strcmp(sub,"jpeg") || !strcmp(sub,"jpg")) return 1;
    if (!strcmp(sub,"png")) return 2;
    return 0;
}

// 2 for front artwork, 1 for a fallback, 0 if unusable.
static int picture(const uint8_t* p, size_t n, unsigned version,
                   const void** out, size_t* bytes) {
    if (n<5 || p[0]>(version==3 ? 1 : 3)) return 0;
    unsigned stride=(p[0]==1 || p[0]==2) ? 2 : 1;
    size_t i=1;
    while (i<n && i<=12 && p[i]) i++;
    if (n-i<2) return 0;
    int mime=media_type(p+1,i-1);
    unsigned type=p[i+1];
    if (!mime || type==1 || type==2 || type>20) return 0;
    i+=2;
    size_t start=i;
    for (;;) {
        if (n-i<stride || i-start>MAX_DESCRIPTION) return 0;
        int end=!p[i] && (stride==1 || !p[i+1]);
        i+=stride;
        if (end) break;
    }
    if (n-i>MAX_IMAGE || !(mime==1 ? jpeg_ok(p+i,n-i) : png_ok(p+i,n-i))) return 0;
    *out=p+i;
    *bytes=n-i;
    return type==3 ? 2 : 1;
}

int music_cover(const void* file_bytes, size_t size, const void** image, size_t* length) {
    if (!image || !length) return 0;
    *image=NULL;
    *length=0;
    const uint8_t* p=file_bytes;
    if (!p || size<10 || memcmp(p,"ID3",3) || p[4]!=0) return 0;
    unsigned version=p[3], flags=p[5];
    if (version!=3 && version!=4) return 0;
    // An unsynchronised payload cannot be safely borrowed as image data.
    if (flags & (version==3 ? 0x9f : 0x8f)) return 0;
    size_t n=syncsafe(p+6);
    if (n>size-10 || n>MAX_TAG) return 0;
    if ((flags&0x10) && (size-10-n<10 || memcmp(p+10+n,"3DI",3) ||
                         memcmp(p+13+n,p+3,7))) return 0;
    p+=10;
    size_t i=0;
    if (flags&0x40) {
        if (n<6) return 0;
        if (version==3) {
            unsigned ext=be32(p);
            if (ext!=6 && ext!=10) return 0;
            i=4+ext;
        } else {
            i=syncsafe(p);
            if (i<6 || p[4]!=1) return 0;
        }
        if (i>n) return 0;
    }
    const void* best=NULL;
    size_t best_size=0;
    for (int frame=0; frame<MAX_FRAMES && i<n && p[i]; frame++) {
        if (n-i<10) return 0;
        const uint8_t* h=p+i;
        size_t len=version==3 ? be32(h+4) : syncsafe(h+4);
        i+=10;
        if (!len || len>n-i) return 0;
        const uint8_t* payload=p+i;
        i+=len;
        if (memcmp(h,"APIC",4)) continue;
        // Skip grouped, compressed, encrypted and unsynchronised frames.
        if ((h[8] & (version==3 ? 0x1f : 0x8f)) ||
            (h[9] & (version==3 ? 0xff : 0xfe))) continue;
        if (h[9]&1) {
            if (len<4 || syncsafe(payload)!=len-4) continue;
            payload+=4;
            len-=4;
        }
        const void* candidate;
        size_t bytes;
        int rank=picture(payload,len,version,&candidate,&bytes);
        if (rank && (rank==2 || !best)) { best=candidate; best_size=bytes; }
        if (rank==2) break;
    }
    if (!best) return 0;
    *image=best;
    *length=best_size;
    return 1;
}
