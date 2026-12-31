#include "seed.h"
#include "yyjson.h"

/* Keep exact token counts. Output-only limits (max_tokens etc.) are not
   full context windows. For conflicting metadata take the smaller bound. */
static int token_count(yyjson_val *v)
{
    const char *s=yyjson_get_str(v);
    int n=0;
    if (yyjson_is_uint(v) && yyjson_get_uint(v)<=100000000u) return (int)yyjson_get_uint(v);
    if (!s || yyjson_get_len(v)>9 || strlen(s)!=yyjson_get_len(v)) return 0;
    for (;*s;++s) {
        if (*s<'0' || *s>'9') return 0;
        n=n*10+(*s-'0');
    }
    return n<=100000000 ? n : 0;
}

static int reported_limit(yyjson_val *model,int current)
{
    static const char *const fields[]={"context_window","context_length","max_context_length",
        "max_model_len","max_context_tokens","context_window_size","max_position_embeddings",NULL};
    static const char *const groups[]={"","metadata","config","capabilities",NULL};
    int i,k;
    for (k=0;groups[k];++k) {
        yyjson_val *obj=k ? yyjson_obj_get(model,groups[k]) : model;
        if (!yyjson_is_obj(obj)) continue;
        for (i=0;fields[i];++i) {
            int n=token_count(yyjson_obj_get(obj,fields[i]));
            if (n && (!current || n<current)) current=n;
        }
    }
    return current;
}

/* A caller-owned, temporary Job. Only rewrite the final path component of
   the typed endpoint. No server-provided URLs or redirects are followed. */
int list_models(Job *j, char **out)
{
    static const char suffix[]="/chat/completions";
    char *path,*last,*body=NULL,*names=NULL,original[sizeof(suffix)+1];
    yyjson_doc *doc=NULL;
    yyjson_val *array,*item;
    const char *seen[128];
    size_t n,i,count,used=0;
    int rc,k,found=0;
    *out=NULL;
    memset(j->model_limits,0,sizeof(j->model_limits));
    if (!valid_url(j->url)) goto invalid;
    path=strchr(j->url+(!strncmp(j->url,"https://",8)?8:7),'/');
    if (!path) goto invalid;
    n=strlen(path);
    if (n && path[n-1]=='/') --n;
    if (n<sizeof(suffix)-1) goto invalid;
    last=path+(n-(sizeof(suffix)-1));
    if (strncmp(last,suffix,sizeof(suffix)-1)) goto invalid;
    strcpy(original,last);
    strcpy(last,"/models");
    rc=http_request(j,NULL,&body);
    strcpy(last,original);
    if (rc!=1) { *out=body; return rc; }

    /* Keep only distinct, printable IDs. The entire response and the list
       are transient. Ignore all other fields, including provider URLs. */
    doc=yyjson_read(body,strlen(body),0);
    array=doc ? yyjson_obj_get(yyjson_doc_get_root(doc),"data") : NULL;
    if (yyjson_is_arr(array)) names=malloc(sizeof(seen)/sizeof(seen[0])*256+1);
    if (names) yyjson_arr_foreach(array,i,count,item) {
        yyjson_val *id=yyjson_obj_get(item,"id");
        const char *s=yyjson_get_str(id);
        const unsigned char *c;
        if (WaitForSingleObject(j->cancel,0)!=WAIT_TIMEOUT) break;
        if (!s || !(n=yyjson_get_len(id)) || n>=256 || strlen(s)!=n ||
            (*j->key && strstr(s,j->key)) || !strncmp(s,"sk-",3)) continue;
        for(c=(const unsigned char *)s;*c && *c>32 && *c<127;++c) {}
        if (*c || strstr(s,"://")) continue;
        for(k=0;k<found;++k) if (!strcmp(seen[k],s)) break;
        j->model_limits[k]=reported_limit(item,j->model_limits[k]);
        if (k<found) continue;
        seen[found++]=s;
        if (used) names[used++]='\n';
        memcpy(names+used,s,n); used+=n;
        if (found==128) break;
    }
    if (doc) yyjson_doc_free(doc);
    SecureZeroMemory(body,strlen(body));
    free(body);
    if (found) { names[used]=0; *out=names; return 1; }
    free(names);
    *out=dupstr(L10N("未找到可用的模型 ID，可直接手填。",
                     "No usable model IDs found. Enter one manually."));
    return 0;
invalid:
    *out=dupstr(L10N("请填写以 /chat/completions 结尾的完整接口地址。",
                     "Enter the full URL ending in /chat/completions."));
    return 0;
}
