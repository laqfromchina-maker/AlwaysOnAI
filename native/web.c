#include "seed.h"

/* A small static audit of an HTML document. No rendering, fetching or JS.
   The lowercase buffer keeps the original byte positions for diagnostics. */
typedef struct {
    const char *start;
    char *out;
    int count;
} Audit;

typedef struct {
    const char *at;
    char name[48];
} Tag;

static int blank(char c)
{
    return c==' ' || c=='\t' || c=='\n' || c=='\r' || c=='\f';
}

static void issue(Audit *a, const char *p, const char *msg, const char *tag)
{
    const char *q;
    int line=1;
    if(a->count++ >= 16) return;
    for(q=a->start;q<p;++q)
        if(*q=='\n' || (*q=='\r' && q[1]!='\n')) ++line;
    /* Only constant labels and bounded ASCII tag names enter the report. */
    a->out+=wsprintfA(a->out,"L%d  %s%s%s%s\r\n",line,msg,
        tag?" <":"",tag?tag:"",tag?">":"");
}

static int in_list(const char *name,const char *list)
{
    size_t n=strlen(name);
    const char *end;
    while((end=strchr(list,' '))!=NULL) {
        if((size_t)(end-list)==n && !memcmp(name,list,n)) return 1;
        list=end+1;
    }
    return !strcmp(list,name);
}

/* Values stay inside the current tag, even for quoted '>' or spaces. */
static int attr_value(const char *p,const char *end,const char *key,const char **from,const char **to)
{
    const char *k,*s,*t;
    int match;
    while(p<end) {
        if(blank(*p) || *p=='/' || *p=='=') { ++p; continue; }
        k=p;
        while(p<end && !blank(*p) && *p!='/' && *p!='=') ++p;
        match=(size_t)(p-k)==strlen(key) && !memcmp(key,k,p-k);
        if(match && !from) return 1;
        while(p<end && blank(*p)) ++p;
        if(p==end || *p!='=') continue;
        ++p;
        while(p<end && blank(*p)) ++p;
        if(p==end) break;
        if(*p=='\'' || *p=='"') {
            char c=*p++;
            s=p;
            while(p<end && *p!=c) ++p;
            t=p;
            if(p<end) ++p;
        } else {
            s=p;
            while(p<end && !blank(*p)) ++p;
            t=p;
        }
        if(match) {
            while(s<t && blank(*s)) ++s;
            while(t>s && blank(t[-1])) --t;
            *from=s; *to=t;
            return t>s;
        }
    }
    return 0;
}

static int attribute(const char *p,const char *end,const char *key,const char *wanted)
{
    const char *s,*t;
    if(!wanted) return attr_value(p,end,key,NULL,NULL);
    return attr_value(p,end,key,&s,&t) && (!*wanted ||
        ((size_t)(t-s)==strlen(wanted) && !memcmp(wanted,s,t-s)));
}

static const char *tag_end(const char *s)
{
    char quote=0;
    for(;*s;++s) {
        if(quote) { if(*s==quote) quote=0; }
        else if(*s=='\'' || *s=='"') quote=*s;
        else if(*s=='>' || *s=='<') break;
    }
    return s;
}

static const char *raw_end(const char *p,const char *name)
{
    size_t n=strlen(name);
    while((p=strstr(p,"</"))!=NULL) {
        p+=2;
        if(!strncmp(p,name,n) && (p[n]=='>' || blank(p[n]))) return p;
    }
    return NULL;
}

static char *lower_copy(const char *html)
{
    char *buf=dupstr(html),*p;
    if(buf) for(p=buf;*p;++p)
        if(*p>='A' && *p<='Z') *p=(char)(*p+'a'-'A');
    return buf;
}

char *web_check(const char *html)
{
    static const char optional[]="html head body p li dt dd rt rp option optgroup colgroup thead tbody tfoot tr td th";
    Tag stack[64];
    Audit a;
    char *buf,*report;
    const char *p,*start,*end,*s;
    int depth=0,doctype=0,lang=0,charset=0,viewport=0,title=0;
    if(!html || strlen(html)>24576 || !utf8_valid(html,(int)strlen(html)))
        return dupstr(L10N("需要不超过 24 KiB 的 UTF-8 网页。","Expected UTF-8 HTML up to 24 KiB."));
    buf=lower_copy(html);
    report=malloc(4096);
    if(!buf || !report) { free(buf); free(report); return NULL; }
    a.start=buf; a.out=report; a.count=0;
    p=a.start;
    while((start=strchr(p,'<'))!=NULL && a.count<16) {
        char name[48];
        int close,i,len=0;
        p=start+1;
        if(!strncmp(p,"!--",3)) {
            end=strstr(p+3,"-->");
            if(!end) { issue(&a,start,L10N("注释未结束","Unclosed comment"),NULL); break; }
            p=end+3; continue;
        }
        close=(*p=='/');
        if(close) ++p;
        if((*p<'a' || *p>'z') && *p!='!') continue;
        s=p;
        while((*s>='a' && *s<='z') || (*s>='0' && *s<='9') ||
              *s=='-' || *s==':' || *s=='_' || *s=='!') ++s;
        len=(int)(s-p);
        if(len>47) { issue(&a,start,L10N("标签名过长","Tag name too long"),NULL); break; }
        memcpy(name,p,len); name[len]=0;
        end=tag_end(s);
        if(*end!='>') { issue(&a,start,L10N("标签或属性未结束","Unclosed tag or quote"),name); break; }
        p=end+1;
        if(*name=='!') {
            while(s<end && blank(*s)) ++s;
            if(!strcmp(name,"!doctype") && !strncmp(s,"html",4) &&
               (s[4]=='>' || blank(s[4]))) doctype=1;
            continue;
        }
        if(close) {
            for(i=depth-1;i>=0 && strcmp(name,stack[i].name);--i) {}
            if(i<0) { issue(&a,start,L10N("多余的结束标签","Unexpected closing tag"),name); continue; }
            while(--depth>i) if(!in_list(stack[depth].name,optional))
                issue(&a,stack[depth].at,L10N("标签未闭合","Unclosed tag"),stack[depth].name);
            continue;
        }
        if(!strcmp(name,"html")) lang=attribute(s,end,"lang","");
        if(!strcmp(name,"meta")) {
            if(attribute(s,end,"charset","utf-8")) charset=1;
            if(attribute(s,end,"name","viewport") && attribute(s,end,"content","")) viewport=1;
        }
        if(!strcmp(name,"img") && !attribute(s,end,"alt",NULL))
            issue(&a,start,L10N("图片缺少 alt 属性","Missing image alt"),name);
        if(in_list(name,"area base br col embed hr img input link meta param source track wbr")) continue;
        if(in_list(name,"script style textarea title")) {
            const char *raw=p;
            p=raw_end(p,name);
            if(!p || !(end=strchr(p+len,'>'))) {
                issue(&a,start,L10N("标签未闭合","Unclosed tag"),name); break;
            }
            while(blank(*raw)) ++raw;
            if(!strcmp(name,"title") && raw<p-2) title=1;
            p=end+1; continue;
        }
        if(end[-1]=='/') continue;
        if(depth && in_list(name,optional) && !strcmp(name,stack[depth-1].name)) --depth;
        if(depth==64) { issue(&a,start,L10N("超出 64 层检查上限","Depth exceeds 64"),name); break; }
        stack[depth].at=start;
        memcpy(stack[depth++].name,name,len+1);
    }
    while(depth--) if(!in_list(stack[depth].name,optional))
        issue(&a,stack[depth].at,L10N("标签未闭合","Unclosed tag"),stack[depth].name);
    if(!doctype) issue(&a,a.start,L10N("建议添加","Add"),"!doctype html");
    if(!lang) issue(&a,a.start,L10N("建议设置 lang","Set lang on"),"html");
    if(!charset) issue(&a,a.start,L10N("建议声明 UTF-8","Declare UTF-8"),"meta");
    if(!viewport) issue(&a,a.start,L10N("建议设置 viewport","Set viewport"),"meta");
    if(!title) issue(&a,a.start,L10N("缺少页面标题","Missing page title"),"title");
    if(!a.count) strcpy(report,L10N("OK  HTML 基础检查通过。未渲染或执行脚本。",
                                   "OK  Basic HTML checks passed. No rendering or script execution."));
    if(a.count>16) strcpy(a.out,L10N("仅列出前 16 条。","First 16 findings only."));
    free(buf);
    return report;
}

/* Decode text only after tokenization. Decoded '<' never starts a tag. */
static int entity(const char *s,const char *end,char **dst)
{
    static const struct { const char *name; const char *text; } named[]={
        {"amp","&"},{"lt","<"},{"gt",">"},{"quot","\""},{"apos","'"},
        {"nbsp"," "},{"copy","©"},{"reg","®"},{"hellip","…"},{"mdash","—"},{"ndash","–"}
    };
    const char *p=s+1,*t=p;
    char *d=*dst;
    unsigned i,u=0,base=10,n;
    while(t<end && *t!=';' && t-s<12) ++t;
    if(t==end || *t!=';' || t==p) return 0;
    if(*p!='#') {
        for(i=0;i<sizeof(named)/sizeof(named[0]);++i)
            if(strlen(named[i].name)==(size_t)(t-p) && !memcmp(named[i].name,p,t-p)) {
                n=(unsigned)strlen(named[i].text);
                memcpy(d,named[i].text,n); *dst=d+n; return (int)(t-s+1);
            }
        return 0;
    }
    ++p;
    if(*p=='x' || *p=='X') { ++p; base=16; }
    for(;p<t;++p) {
        if(*p>='0' && *p<='9') n=*p-'0';
        else if(*p>='a' && *p<='f') n=*p-'a'+10;
        else if(*p>='A' && *p<='F') n=*p-'A'+10;
        else return 0;
        if(n>=base || (u=u*base+n)>0x10ffff) return 0;
    }
    if(u<32 || (u>=0xd800 && u<=0xdfff)) return 0;
    if(u<128) *d++=(char)u;
    else {
        if(u>=65536) *d++=(char)(240|(u>>18));
        if(u>=2048) *d++=(char)((u>=65536?128:224)|((u>>12)&63));
        *d++=(char)((u>=2048?128:192)|((u>>6)&63));
        *d++=(char)(128|(u&63));
    }
    *dst=d; return (int)(t-s+1);
}

static char *plain(char *buf,char *d,const char *s,const char *end,int pre)
{
    while(s<end) {
        int n=(*s=='&') ? entity(s,end,&d) : 0;
        if(n) { s+=n; continue; }
        if(pre && (*s=='\n' || *s=='\r')) {
            if(*s=='\r' && s+1<end && s[1]=='\n') ++s;
            *d++='\r'; *d++='\n';
        } else if(!pre && blank(*s)) {
            if(d>buf && !blank(d[-1])) *d++=' ';
        } else *d++=*s;
        ++s;
    }
    return d;
}

/* Plain text for the local EDIT control. Never emit more than twice the
   input byte count, including CRLF expansion and heading/list markers. */
char *web_preview(const char *html)
{
    char *buf,*out,*d,name[48];
    const char *p,*q,*s,*t;
    int head=0,pre=0,cell=0,close,len;
    if(!html || strlen(html)>24576 || !utf8_valid(html,(int)strlen(html))) return NULL;
    buf=lower_copy(html);
    d=out=malloc(strlen(html)*2+16);
    if(!buf || !out) { free(buf); free(out); return NULL; }
    p=buf;
    if(!strncmp(p,"\xef\xbb\xbf",3)) p+=3;
    while(*p) {
        q=p+1; close=*q=='/';
        if(close) ++q;
        if(*p!='<' || ((*q<'a' || *q>'z') && *q!='!')) {
            q=p+1;
            while(*q && *q!='<') ++q;
            if(!head) d=plain(out,d,html+(p-buf),html+(q-buf),pre);
            p=q; continue;
        }
        if(!strncmp(q,"!--",3)) {
            t=strstr(q+3,"-->"); if(!t) break;
            p=t+3; continue;
        }
        s=q;
        while(*s && !blank(*s) && *s!='>' && *s!='/' && *s!='<') ++s;
        len=(int)(s-q);
        t=tag_end(s);
        if(*t!='>') break;
        p=t+1;
        if(len>=48) continue;
        memcpy(name,q,len); name[len]=0;
        if(!close && in_list(name,"script style title template textarea")) {
            q=raw_end(p,name);
            if(!q || !(t=strchr(q,'>'))) break;
            if(!head && !strcmp(name,"textarea"))
                d=plain(out,d,html+(p-buf),html+(q-2-buf),1);
            p=t+1; continue;
        }
        if(!strcmp(name,"head")) head=!close;
        if(!strcmp(name,"body")) head=0;
        if(head) continue;
        if(!strcmp(name,"pre")) pre=!close;
        if(in_list(name,"p div section article aside header footer nav main h1 h2 h3 h4 h5 h6 br hr pre blockquote ul ol li dl dt dd figure figcaption table tr")) {
            while(d>out && d[-1]==' ') --d;
            if(d>out && (d[-1]!='\n' || !strcmp(name,"br"))) { *d++='\r'; *d++='\n'; }
        }
        if(close) continue;
        if(name[0]=='h' && name[1]>='1' && name[1]<='6' && !name[2]) {
            len=name[1]-'0'; memset(d,'#',len); d+=len; *d++=' ';
        } else if(!strcmp(name,"li")) { *d++='-'; *d++=' '; }
        else if(!strcmp(name,"tr")) cell=0;
        else if(in_list(name,"td th")) {
            if(cell++) { *d++=' '; *d++='|'; *d++=' '; }
        } else if(!strcmp(name,"img") && attr_value(s,t,"alt",&s,&t)) {
            *d++='['; d=plain(out,d,html+(s-buf),html+(t-buf),0); *d++=']';
        }
    }
    free(buf);
    while(d>out && blank(d[-1])) --d;
    *d=0;
    return out;
}
