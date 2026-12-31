#include "seed.h"
#include "yyjson.h"
#include <winsock.h>
#include <wincrypt.h>
#include <time.h>
#include "mbedtls/ssl.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"

/* x86 msvcrt on the oldest targets lacks the modern time64 exports. */
__int64 seed_time(__int64 *p) {
    FILETIME ft;
    ULARGE_INTEGER n;
    GetSystemTimeAsFileTime(&ft);
    n.HighPart=ft.dwHighDateTime; n.LowPart=ft.dwLowDateTime;
    {
        __int64 t=(__int64)(n.QuadPart/10000000u)-11644473600i64;
        if(p) *p=t;
        return t;
    }
}
struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *t, struct tm *out) {
    SYSTEMTIME st; FILETIME ft; ULARGE_INTEGER n;
    if(*t<0 || *t>253402300799i64) return NULL;
    n.QuadPart=(*t+11644473600i64)*10000000i64;
    ft.dwHighDateTime=n.HighPart; ft.dwLowDateTime=n.LowPart;
    if(!FileTimeToSystemTime(&ft,&st)) return NULL;
    memset(out,0,sizeof(*out));
    out->tm_year=st.wYear-1900; out->tm_mon=st.wMonth-1;
    out->tm_mday=st.wDay; out->tm_hour=st.wHour;
    out->tm_min=st.wMinute; out->tm_sec=st.wSecond; out->tm_wday=st.wDayOfWeek;
    return out;
}
mbedtls_ms_time_t mbedtls_ms_time(void){ return GetTickCount(); }

typedef struct {
    int tls, port;
    char host[256], authority[264];
    const char *path;
} Endpoint;

static int endpoint(const char *url, Endpoint *e){
    const char *p,*a,*end;
    size_t i;
    if(!url || strlen(url)>=2048) return 0;
    if(!strncmp(url,"https://",8)){e->tls=1; p=url+8;}
    else if(!strncmp(url,"http://",7)){e->tls=0; p=url+7;}
    else return 0;
    a=p;
    while(*p && *p!=':' && *p!='/'){
        char c=*p++;
        if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='-')) return 0;
    }
    if(p==a || p-a>253 || a[0]=='.' || p[-1]=='.') return 0;
    memcpy(e->host,a,p-a); e->host[p-a]=0;
    if(strstr(e->host,"..") || (!e->tls && strcmp(e->host,"127.0.0.1"))) return 0;
    e->port=e->tls?443:80;
    if(*p==':'){
        e->port=0; ++p; end=p;
        while(*p>='0'&&*p<='9'){
            if(p-end>=5) return 0;
            e->port=e->port*10+*p++-'0';
        }
        if(!e->port || e->port>65535) return 0;
    }
    if(*p!='/') return 0;
    memcpy(e->authority,a,p-a); e->authority[p-a]=0;
    e->path=p;
    for(i=0;p[i];i++) if((unsigned char)p[i]<=32 || (unsigned char)p[i]>126 || strchr("\\?#\"@",p[i])) return 0;
    return 1;
}
int valid_url(const char *url){Endpoint e;return endpoint(url,&e);}

typedef struct {
    SOCKET sock;
    HANDLE cancel;
    DWORD start;
    HCRYPTPROV provider;
    int tls, timed_out, eof;
    mbedtls_ctr_drbg_context rng;
    mbedtls_ssl_config cfg;
    mbedtls_ssl_context ssl;
    mbedtls_x509_crt ca;
    char block[8192];
    int pos, end;
    unsigned wire;
} Channel;

static int interrupted(Channel *c, DWORD limit) {
    if(GetTickCount()-c->start>=limit) c->timed_out=1;
    return c->timed_out || WaitForSingleObject(c->cancel,0)!=WAIT_TIMEOUT;
}
static int ready(Channel *c,int writing,DWORD limit){
    struct timeval tv;
    fd_set s,fail;
    while(!interrupted(c,limit)){
        int r;
        FD_ZERO(&s); FD_SET(c->sock,&s);
        FD_ZERO(&fail); FD_SET(c->sock,&fail);
        tv.tv_sec=0; tv.tv_usec=150000;
        r=select(0,writing?NULL:&s,writing?&s:NULL,&fail,&tv);
        if(r<0 || fail.fd_count) return 0;
        if(r>0) return 1;
    }
    return 0;
}
static int dial(Channel *c,Endpoint *e){
    struct sockaddr_in addr;
    struct hostent *dns;
    char **ip;
    memset(&addr,0,sizeof(addr)); addr.sin_family=AF_INET;
    addr.sin_port=htons((u_short)e->port);
    dns=gethostbyname(e->host);
    if(!dns || dns->h_addrtype!=AF_INET || dns->h_length!=4) return 0;
    for(ip=dns->h_addr_list; *ip && !interrupted(c,15000); ip++){
        u_long nonblock=1;
        int err=0,len=sizeof(err);
        memcpy(&addr.sin_addr,*ip,4);
        if(!e->tls && addr.sin_addr.s_addr!=htonl(0x7f000001)) return 0;
        c->sock=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        if(c->sock==INVALID_SOCKET) return 0;
        if(ioctlsocket(c->sock,FIONBIO,&nonblock)==0 &&
           (connect(c->sock,(struct sockaddr*)&addr,sizeof(addr))==0 ||
            (WSAGetLastError()==WSAEWOULDBLOCK && ready(c,1,15000) &&
             getsockopt(c->sock,SOL_SOCKET,SO_ERROR,(char*)&err,&len)==0 && err==0))) return 1;
        closesocket(c->sock); c->sock=INVALID_SOCKET;
    }
    return 0;
}
static int net_send(void *arg,const unsigned char *p,size_t n){
    Channel *c=arg;
    int r;
    do{
        if(!ready(c,1,120000)) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        r=send(c->sock,(const char*)p,(int)n,0);
    }while(r==SOCKET_ERROR && WSAGetLastError()==WSAEWOULDBLOCK);
    return r<0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : r;
}
static int net_recv(void *arg,unsigned char *p,size_t n){
    Channel *c=arg;
    int r;
    do{
        if(!ready(c,0,120000)) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        r=recv(c->sock,(char*)p,(int)n,0);
    }while(r==SOCKET_ERROR && WSAGetLastError()==WSAEWOULDBLOCK);
    return r<0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : r;
}
static int entropy(void *ctx,unsigned char *p,size_t n){
    Channel *c=ctx;
    return CryptGenRandom(c->provider,(DWORD)n,p) ? 0 : -1;
}

static const char *handshake(Channel *c,const char *host){
    HRSRC resource;
    HGLOBAL data;
    DWORD size;
    unsigned char *pem;
    int r;
    if(!CryptAcquireContextA(&c->provider,NULL,NULL,PROV_RSA_FULL,CRYPT_VERIFYCONTEXT) ||
       mbedtls_ctr_drbg_seed(&c->rng,entropy,c,NULL,0)) return L10N("系统安全随机数不可用，已停止联网。","Secure randomness unavailable. Connection stopped.");
    resource=FindResourceA(NULL,MAKEINTRESOURCEA(401),MAKEINTRESOURCEA(10));
    if(!resource || !(size=SizeofResource(NULL,resource)) || !(data=LoadResource(NULL,resource)) ||
       !LockResource(data)) return L10N("找不到内置证书包。","Embedded certificates not found.");
    pem=malloc(size+1);
    if(!pem) return L10N("内存不足。","Out of memory.");
    memcpy(pem,LockResource(data),size); pem[size]=0;
    r=mbedtls_x509_crt_parse(&c->ca,pem,size+1);
    free(pem);
    if(r<0 || !c->ca.raw.p) return L10N("无法载入可信根证书。","Cannot load trusted roots.");
    if(mbedtls_ssl_config_defaults(&c->cfg,MBEDTLS_SSL_IS_CLIENT,MBEDTLS_SSL_TRANSPORT_STREAM,
                                   MBEDTLS_SSL_PRESET_DEFAULT)) return L10N("TLS 初始化失败。","TLS initialization failed.");
    mbedtls_ssl_conf_ca_chain(&c->cfg,&c->ca,NULL);
    mbedtls_ssl_conf_authmode(&c->cfg,MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_rng(&c->cfg,mbedtls_ctr_drbg_random,&c->rng);
    if(mbedtls_ssl_setup(&c->ssl,&c->cfg) || mbedtls_ssl_set_hostname(&c->ssl,host))
        return L10N("TLS 会话初始化失败。","Cannot create a TLS session.");
    mbedtls_ssl_set_bio(&c->ssl,c,net_send,net_recv,NULL);
    r=mbedtls_ssl_handshake(&c->ssl);
    if(r==MBEDTLS_ERR_X509_CERT_VERIFY_FAILED || (!r && mbedtls_ssl_get_verify_result(&c->ssl)))
        return L10N("证书验证失败。请检查系统时间、接口域名及证书链。","Certificate rejected. Check system time, domain and certificate chain.");
    if(r) return L10N("TLS 1.2 握手失败，请核对接口和网络。","TLS 1.2 handshake failed. Check the endpoint and network.");
    c->tls=1;
    return NULL;
}

static int transmit(Channel *c, const char *data){
    size_t len=strlen(data);
    while(len){
        int n=c->tls ? mbedtls_ssl_write(&c->ssl,(const unsigned char *)data,len)
                     : net_send(c,(const unsigned char*)data,len);
        if(n<=0) return 0;
        len-=n; data+=n;
    }
    return 1;
}

/* HTTP/1.1 with no compression or redirects. Bound both the wire data
   and decoded body. A truncated response must never dispatch a tool. */
static int refill(Channel *c){
    int r;
    if(c->pos<c->end) return 1;
    r=c->tls ? mbedtls_ssl_read(&c->ssl,(unsigned char*)c->block,sizeof(c->block))
             : net_recv(c,(unsigned char*)c->block,sizeof(c->block));
    if(r<=0){
        c->eof=c->tls ? r==MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY : r==0;
        return 0;
    }
    c->wire+=(unsigned)r;
    if(c->wire>NET_LIMIT+131072) return 0;
    c->end=r; c->pos=0;
    return 1;
}
static int line(Channel *c,char *s,size_t cap){
    size_t n=0;
    while(n+1<cap && refill(c)){
        char b=c->block[c->pos++];
        if(!b) return 0;
        if(b=='\r'){
            s[n]=0;
            return refill(c) && c->block[c->pos++]=='\n';
        }
        if(b=='\n') return 0;
        s[n++]=b;
    }
    return 0;
}
static int exact(Channel *c,char *p,unsigned n){
    while(n){
        unsigned take;
        if(!refill(c)) return 0;
        take=c->end-c->pos;
        if(take>n) take=n;
        memcpy(p,c->block+c->pos,take);
        c->pos+=take; p+=take; n-=take;
    }
    return 1;
}
static int count_value(const char *p,unsigned base,unsigned *count){
    unsigned n=0;
    const char *start=p;
    for(; *p && *p!=';' && *p!=' ' && *p!='\t'; p++){
        unsigned digit;
        if(*p>='0' && *p<='9') digit=*p-'0';
        else if(base==16 && *p>='A' && *p<='F') digit=*p-'A'+10;
        else if(base==16 && *p>='a' && *p<='f') digit=*p-'a'+10;
        else return 0;
        n=n*base+digit;
        if(n>NET_LIMIT) return 0;
    }
    if(p==start) return 0;
    while(*p==' ' || *p=='\t') p++;
    if(*p && !(base==16 && *p==';')) return 0;
    *count=n; return 1;
}
static const char *response(Channel *c,char **out,int *overflow){
    char header[4096], *body;
    unsigned n=0, size=0, total=0;
    int chunked=0, fixed=0,rejected=0;
    const char *error=L10N("HTTP 响应不完整、格式错误或超过 512 KiB。","Incomplete or invalid HTTP reply, or over 512 KiB.");
    if(!line(c,header,sizeof(header)) ||
       (strncmp(header,"HTTP/1.1 ",9) && strncmp(header,"HTTP/1.0 ",9)) ||
       strlen(header)<12 || (header[12] && header[12]!=' ')) return error;
    header[12]=0;
    if(overflow && (!strcmp(header+9,"400") || !strcmp(header+9,"413") || !strcmp(header+9,"422")))
        rejected=1;
    else if(strcmp(header+9,"200")){
        char *s=header+9;
        if(!strcmp(s,"401") || !strcmp(s,"403")) return L10N("接口拒绝访问，请核对密钥与模型权限。","Access denied. Check the API key and model permissions.");
        if(!strcmp(s,"402")) return L10N("接口余额不足。","Insufficient API credit.");
        if(!strcmp(s,"404")) return L10N("HTTP 404，请检查完整接口地址与模型名称。","HTTP 404. Check the full URL and model ID.");
        if(!strcmp(s,"429")) return L10N("HTTP 429，接口请求过多或额度受限。","HTTP 429. API rate or quota exceeded.");
        if(*s=='3') return L10N("已拒绝重定向。请直接填写最终接口地址。","Redirect blocked. Enter the final URL.");
        if(*s=='5') return L10N("模型服务暂时不可用。","Model service unavailable.");
        return L10N("接口拒绝了请求，请检查模型 ID 和工具调用支持。","Request rejected. Check the model ID and tool support.");
    }
    for(;;){
        char *v;
        if(!line(c,header,sizeof(header))) return error;
        total+=(unsigned)strlen(header)+2;
        if(total>32768) return error;
        if(!header[0]) break;
        v=strchr(header,':');
        if(!v || v==header) return error;
        *v++=0; while(*v==' '||*v=='\t') v++;
        if(!_stricmp(header,"content-length")){
            if(chunked || fixed || !count_value(v,10,&size)) return error;
            fixed=1;
        }else if(!_stricmp(header,"transfer-encoding")){
            if(chunked || fixed || _stricmp(v,"chunked")) return error;
            chunked=1;
        }else if(!_stricmp(header,"content-encoding") && _stricmp(v,"identity")) return error;
    }
    body=malloc((fixed ? size : NET_LIMIT)+1);
    if(!body) return L10N("内存不足。","Out of memory.");
    if(chunked) {
        for(;;){
            if(!line(c,header,sizeof(header)) || !count_value(header,16,&size) || size>NET_LIMIT-n) goto fail;
            if(!size){
                do { if(!line(c,header,sizeof(header))) goto fail; } while(*header);
                break;
            }
            if(!exact(c,body+n,size) || !line(c,header,sizeof(header)) || *header) goto fail;
            n+=size;
        }
    } else if(fixed) {
        if(!exact(c,body,size)) goto fail;
        n=size;
    } else {
        while(refill(c)){
            size=c->end-c->pos;
            if(size>NET_LIMIT-n || !exact(c,body+n,size)) goto fail;
            n+=size;
        }
        if(!c->eof) goto fail;
    }
    if(!n || !utf8_valid(body,n)) goto fail;
    body[n]=0;
    if(rejected){
        yyjson_doc *doc=yyjson_read(body,n,0);
        yyjson_val *obj=doc?yyjson_obj_get(yyjson_doc_get_root(doc),"error"):NULL;
        const char *code=yyjson_get_str(yyjson_obj_get(obj,"code"));
        const char *msg=yyjson_get_str(yyjson_obj_get(obj,"message"));
        *overflow=(code && (!strcmp(code,"context_length_exceeded") || !strcmp(code,"context_window_exceeded"))) ||
            (msg && (strstr(msg,"maximum context length") || strstr(msg,"context length exceeded") ||
                     strstr(msg,"exceeds the context window")));
        if(doc) yyjson_doc_free(doc);
        free(body);
        return *overflow ? L10N("模型上下文已满，请压缩或缩短输入。","Model context full. Compact or shorten the message.") :
            L10N("请求被拒绝，请检查模型、推理参数和工具支持。","Request rejected. Check the model, reasoning and tool support.");
    }
    *out=body; return NULL;
fail:
    free(body); return error;
}

int http_completion(Job *j,const char *json,char **out,int *overflow){
    Endpoint e;
    WSADATA wsa;
    Channel *c;
    const char *err=NULL;
    char *hdr=NULL;
    char size[16];
    const unsigned char *p;
    int stopped;
    *out=NULL;
    if(!endpoint(j->url,&e)) err=L10N("无效的接口地址。请用 HTTPS 完整地址，HTTP 只限 127.0.0.1。","Use a full HTTPS URL. HTTP is limited to 127.0.0.1.");
    for(p=(const unsigned char*)j->key;*p;p++) if(*p<33 || *p>126) err=L10N("密钥中有空白或非法字符。","Invalid API key characters.");
    if(json && strlen(json)>REQUEST_LIMIT) err=L10N("请求超过 8 MiB，请压缩上下文。","Request exceeds 8 MiB. Compact the context.");
    if(err){ *out=dupstr(err); return 0; }
    if(WaitForSingleObject(j->cancel,0)!=WAIT_TIMEOUT) return -1;
    c=calloc(1,sizeof(*c));
    if(!c || WSAStartup(MAKEWORD(1,1),&wsa)){
        free(c); *out=dupstr(L10N("内存不足或 Winsock 不可用。","Out of memory or Winsock unavailable.")); return 0;
    }
    c->cancel=j->cancel; c->start=GetTickCount(); c->sock=INVALID_SOCKET;
    mbedtls_ctr_drbg_init(&c->rng);
    mbedtls_ssl_config_init(&c->cfg); mbedtls_ssl_init(&c->ssl); mbedtls_x509_crt_init(&c->ca);
    if(!dial(c,&e)) err=L10N("无法连接接口，请检查域名、端口、网络及防火墙。","Connection failed. Check domain, port, network and firewall.");
    else if(e.tls) err=handshake(c,e.host);
    if(!err){
        wsprintfA(size,"%u",(unsigned)(json?strlen(json):0));
        hdr=join(json?"POST ":"GET ",e.path," HTTP/1.1\r\nHost: ",e.authority,
                 "\r\nUser-Agent: AlwaysOnAI/1\r\nConnection: close\r\nAccept: application/json\r\n",
                 *j->key?"Authorization: Bearer ":"",j->key,*j->key?"\r\n":"",
                 "Content-Type: application/json\r\nContent-Length: ",size,"\r\n\r\n",NULL);
        if(!hdr || !transmit(c,hdr) || (json && !transmit(c,json))) err=L10N("发送请求失败。","Could not send the request.");
        if(hdr){ SecureZeroMemory(hdr,strlen(hdr)); free(hdr); }
        if(!err) err=response(c,out,overflow);
    }
    if(c->sock!=INVALID_SOCKET) closesocket(c->sock);
    mbedtls_ssl_free(&c->ssl); mbedtls_ssl_config_free(&c->cfg);
    mbedtls_x509_crt_free(&c->ca); mbedtls_ctr_drbg_free(&c->rng);
    if(c->provider) CryptReleaseContext(c->provider,0);
    if(c->timed_out) err=L10N("网络请求超时。","Network request timed out.");
    stopped=WaitForSingleObject(j->cancel,0)!=WAIT_TIMEOUT;
    free(c); WSACleanup();
    if(stopped || err){
        free(*out); *out=dupstr(stopped?L10N("已停止。","Stopped."):err);
        return stopped?-1:0;
    }
    return 1;
}

int http_request(Job *j,const char *json,char **out){
    return http_completion(j,json,out,NULL);
}
