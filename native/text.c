#include "seed.h"
#include <stdarg.h>

int use_english;

/* Do not approve a preview rendered as missing glyphs on a bare XP system.
   The dialog itself also checks the displayed text for truncation. */
int preview_supported(const char *s) {
    WCHAR *w, *p;
    int ok = 1;
    if (han_mode==2 || (!han_mode && !use_english)) return 1;
    w=from_utf8(s);
    if(!w) return 0;
    if (han_mode==1) {
        ok=han_supported(w);
        free(w);
        return ok;
    }
    for (p=w; *p; ++p) {
        if (*p > 255 && !(*p >= 0x2010 && *p <= 0x201d) && *p != 0x2026) {
            ok=0;
            break;
        }
    }
    free(w);
    return ok;
}

char *dupstr(const char *s) {
    size_t n;
    char *p;
    if (!s) return NULL;
    n = strlen(s)+1;
    p = malloc(n);
    if (p) memcpy(p,s,n);
    return p;
}

char *join(const char *first, ...) {
    size_t n=0;
    char *out, *p;
    const char *s;
    va_list args;
    va_start(args,first);
    for(s=first; s; s=va_arg(args,const char *)){
        size_t len=strlen(s);
        if(len>4u*NET_LIMIT-n){ va_end(args); return NULL; }
        n+=len;
    }
    va_end(args);
    p=out=malloc(n+1);
    if(!p) return NULL;
    va_start(args,first);
    for(s=first; s; s=va_arg(args,const char *)){
        size_t len=strlen(s);
        memcpy(p,s,len); p+=len;
    }
    va_end(args);
    *p=0;
    return out;
}

/* Win9x and pre-Vista UTF-8 conversions differ for malformed input. Use
   the same scalar and surrogate validation on every system. */
static int decode(const unsigned char *s, size_t n, WCHAR *out) {
    const unsigned char *end=s+n;
    while(s<end){
        unsigned cp=*s++, need, lo;
        if(cp==0) return 0;
        if(cp<128){ if(out) *out++=(WCHAR)cp; continue; }
        if(cp<0xc2 || cp>0xf4) return 0;
        if(cp<0xe0){need=1; lo=128; cp&=31;}
        else if(cp<0xf0){need=2; lo=2048; cp&=15;}
        else {need=3; lo=65536; cp&=7;}
        if((size_t)(end-s)<need) return 0;
        while(need--){
            if((*s&0xc0)!=0x80) return 0;
            cp=(cp<<6)|(*s++&63);
        }
        if(cp<lo || (cp>=0xd800 && cp<=0xdfff) || cp>0x10ffff) return 0;
        if(out){
            if(cp>=65536){
                cp-=65536;
                *out++=(WCHAR)(0xd800+(cp>>10));
                cp=0xdc00+(cp&1023);
            }
            *out++=(WCHAR)cp;
        }
    }
    if(out) *out=0;
    return 1;
}

int utf8_valid(const char *s,int len) {
    return s && len>=0 && decode((const unsigned char *)s,(size_t)len,NULL);
}
WCHAR *from_utf8(const char *s) {
    WCHAR *w;
    size_t n;
    if(!s || (n=strlen(s))>4u*NET_LIMIT) return NULL;
    w=malloc((n+1)*sizeof(WCHAR));
    if(w && !decode((const unsigned char*)s,n,w)){ free(w); return NULL; }
    return w;
}

char *wide_utf8(const WCHAR *w) {
    size_t n;
    unsigned char *p, *out;
    if(!w || (n=wcslen(w))>4u*NET_LIMIT) return NULL;
    p=out=malloc(n*3+1);
    if(!p) return NULL;
    while(*w){
        unsigned cp=*w++;
        if(cp>=0xd800 && cp<=0xdfff){
            if(cp>0xdbff || *w<0xdc00 || *w>0xdfff){free(out);return NULL;}
            cp=0x10000+((cp-0xd800)<<10)+(*w++-0xdc00);
        }
        if(cp<128){*p++=(unsigned char)cp;continue;}
        if(cp<2048) *p++=(unsigned char)(192|(cp>>6));
        else {
            if(cp>=65536){
                *p++=(unsigned char)(240|(cp>>18));
                *p++=(unsigned char)(128|((cp>>12)&63));
            }else *p++=(unsigned char)(224|(cp>>12));
            *p++=(unsigned char)(128|((cp>>6)&63));
        }
        *p++=(unsigned char)(128|(cp&63));
    }
    *p=0;
    return (char*)out;
}
#ifdef UNICODE
TCHAR *to_native(const char *s){ return from_utf8(s); }
TCHAR *to_transcript(const char *s){ return from_utf8(s); }
char *to_utf8(const TCHAR *s){ return wide_utf8(s); }
#else
char *to_utf8(const TCHAR *s) {
    int n=s ? MultiByteToWideChar(CP_ACP,0,s,-1,NULL,0):0;
    WCHAR *w=n ? malloc(n*sizeof(WCHAR)):NULL;
    char *res=w && MultiByteToWideChar(CP_ACP,0,s,-1,w,n) ? wide_utf8(w):NULL;
    free(w);
    return res;
}
static char *ansi_text(const char *s,int strict) {
    WCHAR *w=from_utf8(s);
    int n=w ? WideCharToMultiByte(CP_ACP,0,w,-1,NULL,0,NULL,NULL):0;
    char *out=n ? malloc(n):NULL;
    if(out && !WideCharToMultiByte(CP_ACP,0,w,-1,out,n,NULL,NULL)){free(out);out=NULL;}
    if(out && strict){
        char *back=to_utf8(out);
        if(!back || strcmp(back,s)){free(out);out=NULL;}
        free(back);
    }
    free(w);
    return out;
}
TCHAR *to_native(const char *s){ return ansi_text(s,1); }
/* A single emoji must not hide the rest of an answer on Windows 98.
   Paths, commands and every approval still require round-trip conversion. */
TCHAR *to_transcript(const char *s){ return ansi_text(s,0); }
#endif
