#include <stddef.h>
#include <stdarg.h>
/* Legacy MSVCRT has _vsnprintf only. Mbed TLS formatting helpers treat a
   negative return as truncation. Never leave an unterminated output. */
extern int __cdecl _vsnprintf(char *, size_t, const char *, va_list);
int __cdecl snprintf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap;
    int r;
    if(!buf || !n) return -1;
    va_start(ap,fmt);
    r=_vsnprintf(buf,n,fmt,ap);
    va_end(ap);
    if(r<0 || (size_t)r>=n){buf[n-1]=0; return -1;}
    return r;
}
