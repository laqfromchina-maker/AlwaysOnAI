#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "seed.h"
#include <shlobj.h>

/* UTF-8 between modules. Only calls into the dialog manager use TCHAR. */
#define UI_NOTICE (WM_APP + 1)
#define UI_DONE   (WM_APP + 2)
#define MAX_RECENT 8
#define DEFAULT_URL "https://api.deepseek.com/chat/completions"
#define DEFAULT_MODEL "deepseek-flash"
typedef struct Profile {
    char url[2048], model[256], key[512], effort[12];
    int tools, context, delegate, model_limit, compress;
} Profile;
static const char *const efforts[] = {"", "low", "medium", "high", "xhigh", "max", "none"};
static const int windows[] = {0,8192,16384,32768,65536,131072,262144,524288,1048576,-1};
#define EFFORT_COUNT ((int)(sizeof(efforts) / sizeof(efforts[0])))
#define WINDOW_COUNT ((int)(sizeof(windows) / sizeof(windows[0])))
typedef struct Preview { const char *title, *body; } Preview;
static HINSTANCE app;
static Job job;
static Profile recent[MAX_RECENT], candidate;
static int count, busy, closing;
static char *question, *answer;
static int result;
static char chat_id[9];
static volatile LONG finished;

static void erase(void *buffer, size_t n)
{
    volatile char *p = (volatile char *)buffer;
    while (n--) *p++ = 0;
}

static void warn(HWND w, const char *text)
{
    TCHAR *s = to_native(text);
    seed_message(w, s ? s : _T("Cannot display this text."), _T("AlwaysOn AI"), MB_ICONWARNING | MB_OK);
    free(s);
}

static int put(HWND w, int id, const char *text)
{
    TCHAR *s = text ? to_native(text) : NULL;
    int ok = s && SetDlgItemText(w, id, s);
    if (s && id == 23) erase(s, lstrlen(s) * sizeof(TCHAR));
    free(s);
    return ok;
}

static char *read_edit(HWND w, int id)
{
    HWND control = GetDlgItem(w, id);
    int n = GetWindowTextLength(control);
    TCHAR *s;
    char *utf;
    if (n < 0 || n > 524288) return NULL;
    s = (TCHAR *)calloc(n + 1, sizeof(TCHAR));
    if (!s) return NULL;
    utf = (GetWindowText(control, s, n + 1) || n == 0) ? to_utf8(s) : NULL;
    if (id == 23) erase(s, (n + 1) * sizeof(TCHAR));
    free(s);
    return utf;
}

static char *lines(const char *text)
{
    char *res, *out;
    if (!text || strlen(text) > NET_LIMIT) return NULL;
    out = res = (char *)malloc(2 * strlen(text) + 128); /* Reserve space for a truncation notice. */
    if (!out) return NULL;
    while (*text) {
        if (*text == '\r' || *text == '\n') {
            if (*text == '\r' && text[1] == '\n') ++text;
            *out++ = '\r';
            *out++ = '\n';
        } else *out++ = *text;
        ++text;
    }
    *out = 0;
    return res;
}

static void append(const char *prefix, const char *message)
{
    HWND view = GetDlgItem(job.owner, 16);
    char *line = join("\r\n\r\n", prefix, message, NULL);
    char *body = lines(line);
    TCHAR *s;
    int n;
    free(line);
    if (body && strlen(body) > 52000) {
        n = 52000;
        while (((unsigned char)body[n] & 0xc0) == 0x80) --n;
        body[n] = 0;
        strcat(body, L10N("\r\n（内容过长，显示已截断）", "\r\n(Message too long. Only the first part is shown.)"));
    }
    s = body ? to_transcript(body) : NULL;
    free(body);
    if (!s) { warn(job.owner, L10N("当前系统无法显示这段消息。", "This computer cannot display this message.")); return; }
    if (GetWindowTextLength(view) + lstrlen(s) > 60000)
        put(job.owner, 16, L10N("（较早的内容已收起）", "(Earlier messages hidden.)"));
    SendMessage(view, EM_SETSEL, 0x7fffffff, 0x7fffffff);
    SendMessage(view, EM_REPLACESEL, FALSE, (LPARAM)s);
    SendMessage(view, EM_SCROLLCARET, 0, 0);
    free(s);
}

static int add_item(HWND w, int id, const char *text)
{
    TCHAR *s = text ? to_native(text) : NULL;
    int index = s ? (int)SendDlgItemMessage(w, id, CB_ADDSTRING, 0, (LPARAM)s) : CB_ERR;
    free(s);
    return index;
}

static int selection(HWND w, int id)
{
    return (int)SendDlgItemMessage(w, id, CB_GETCURSEL, 0, 0);
}

/* Store only the last confirmed, non-secret form values. Never serialize
   Profile or Job as a block. Use the existing bounded, local-only writer. */
static int model_preferences(Profile *p, int save)
{
    Job disk={0};
    char *data=NULL,*body=NULL,*model,*opts,flags[24];
    int effort=0,context=0,i,ok=0,limit=0,compress=1;
    DWORD n=GetEnvironmentVariable(_T("ALWAYSONAI_HOME"),disk.root,MAX_PATH);
    if (!n) n=GetEnvironmentVariable(_T("APPDATA"),disk.root,MAX_PATH);
    if (!n) {
        LPITEMIDLIST pidl=NULL;
        if (FAILED(SHGetSpecialFolderLocation(NULL,CSIDL_APPDATA,&pidl)) || !pidl) return 0;
        i=SHGetPathFromIDList(pidl,disk.root);
        CoTaskMemFree(pidl);
        if (!i) return 0;
        n=lstrlen(disk.root);
    }
    if (n<3 || n>=MAX_PATH || !valid_root(disk.root)) return 0;
    disk.mode=1;
    if (save) {
        if (strstr(p->url,"sk-") || !strncmp(p->model,"sk-",3) ||
            (*p->key && (strstr(p->url,p->key) || strstr(p->model,p->key)))) return 0;
        for (i=0;i<count;++i)
            if (*recent[i].key && (strstr(p->url,recent[i].key) || strstr(p->model,recent[i].key))) return 0;
        for (i=0;i<EFFORT_COUNT;++i) if (!strcmp(p->effort,efforts[i])) effort=i;
        for (i=0;i<WINDOW_COUNT;++i) if (p->context==windows[i]) context=i;
        wsprintfA(flags,"v2%d%d%d%d%d/%d",effort,context,!!p->tools,!!p->delegate,!!p->compress,p->model_limit);
        body=join(p->url,"\n",p->model,"\n",flags,NULL);
        ok=body && file_tool(&disk,"write_file","AlwaysOnAI/model.cfg",body,"utf8",NULL,&data)==1;
    } else if (file_tool(&disk,"read_file","AlwaysOnAI/model.cfg",NULL,NULL,NULL,&data)==1 &&
               (model=strchr(data,'\n'))!=NULL && (opts=strchr(model+1,'\n'))!=NULL) {
        *model++=0; *opts++=0;
        if (strlen(data)>=sizeof(p->url) || !valid_url(data) ||
            !*model || strlen(model)>=sizeof(p->model) || strlen(opts)<6) goto done;
        for (i=0;model[i];++i) if ((unsigned char)model[i]<=32 || model[i]==127) goto done;
        effort=opts[2]-'0'; context=opts[3]-'0';
        if (effort<0 || effort>=EFFORT_COUNT || context<0 || context>=WINDOW_COUNT ||
            (opts[4]!='0' && opts[4]!='1') || (opts[5]!='0' && opts[5]!='1')) goto done;
        if (!strncmp(opts,"v1",2) && !opts[6] && context<5) {
            /* v1 stored a turn-count index. Only "no history" translates. */
            context=context ? 0 : WINDOW_COUNT-1;
        } else if (!strncmp(opts,"v2",2) && (opts[6]=='0' || opts[6]=='1') &&
                   opts[7]=='/' && opts[8] && strlen(opts+8)<=9) {
            compress=opts[6]=='1';
            for (i=8;opts[i];++i) {
                if (opts[i]<'0' || opts[i]>'9') goto done;
                limit=limit*10+(opts[i]-'0');
            }
            if (limit>100000000) goto done;
        } else goto done;
        strcpy(p->url,data); strcpy(p->model,model); p->key[0]=0;
        strcpy(p->effort,efforts[effort]); p->context=windows[context]; p->model_limit=limit;
        p->tools=opts[4]=='1'; p->delegate=opts[5]=='1'; p->compress=compress; ok=1;
    }
done:
    free(data); free(body);
    return ok;
}

/* The combo owns per-ID metadata. A case-sensitive match against both
   fields is required, including when the user types an ID by hand. */
static char source_url[2048];
static int listed;

static int model_index(HWND w,const char *model)
{
    TCHAR name[256],*wanted=model ? to_native(model) : NULL;
    int n=(int)SendDlgItemMessage(w,22,CB_GETCOUNT,0,0),i;
    if (!wanted) return -1;
    for (i=0;i<n;++i) {
        int len=(int)SendDlgItemMessage(w,22,CB_GETLBTEXTLEN,i,0);
        if (len>=0 && len<256 && SendDlgItemMessage(w,22,CB_GETLBTEXT,i,(LPARAM)name)==len &&
            !lstrcmp(name,wanted)) break;
    }
    free(wanted);
    return i<n ? i : -1;
}

static int window_limit(HWND w,const char *url,int index)
{
    int limit;
    if (!url || !*source_url || strcmp(url,source_url) || index<0) return 0;
    limit=(int)SendDlgItemMessage(w,22,CB_GETITEMDATA,index,0);
    return limit>0 ? limit : 0;
}

static void show_limit(HWND w,int selection_changed)
{
    char text[160],*url=read_edit(w,21),*model=selection_changed ? NULL : read_edit(w,22);
    int index=selection_changed ? selection(w,22) : model_index(w,model);
    int limit=window_limit(w,url,index);
    if (limit) {
        wsprintfA(text,listed ? L10N("接口返回的窗口上限为 %d tokens","Provider window limit is %d tokens.") :
                  L10N("上次识别的窗口上限为 %d tokens","Last reported window limit was %d tokens."),limit);
        put(w,65,text);
    } else put(w,65,listed && index>=0 && url && !strcmp(url,source_url) ?
        L10N("接口未提供此模型的窗口上限。","The provider did not specify a limit for this model.") :
        L10N("尚未获取此模型的窗口上限。","No window limit detected for this model."));
    free(url); free(model);
}

static void model_choices(HWND w,const Profile *active)
{
    int i;
    listed=0;
    strcpy(source_url,active ? active->url : DEFAULT_URL);
    SendDlgItemMessage(w,22,CB_RESETCONTENT,0,0);
    add_item(w,22,DEFAULT_MODEL);
    add_item(w,22,"deepseek-v4-pro");
    for (i=0;i<=count;++i) {
        const Profile *p=i<count ? &recent[i] : active;
        int index;
        if (!p) continue;
        index=model_index(w,p->model);
        if (index<0) index=add_item(w,22,p->model);
        if (index>=0 && !strcmp(source_url,p->url))
            SendDlgItemMessage(w,22,CB_SETITEMDATA,index,p->model_limit);
    }
}

static void load_profile(HWND w, int index)
{
    Profile *p;
    int i, effort=0, context=0;
    if (index < 0 || index > count) return;
    p = index ? &recent[index - 1] : (!count && model_preferences(&candidate,0) ? &candidate : NULL);
    put(w, 21, p ? p->url : DEFAULT_URL);
    model_choices(w,p);
    put(w, 22, p ? p->model : DEFAULT_MODEL);
    put(w, 23, p ? p->key : "");
    CheckDlgButton(w, 24, !p || p->tools ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(w, 62, p && p->delegate ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(w, 66, !p || p->compress ? BST_CHECKED : BST_UNCHECKED);
    if (p) {
        for (i=0; i<EFFORT_COUNT; ++i) if (!strcmp(p->effort,efforts[i])) effort=i;
        for (i=0; i<WINDOW_COUNT; ++i) if (p->context==windows[i]) context=i;
    }
    SendDlgItemMessage(w, 60, CB_SETCURSEL, effort, 0);
    SendDlgItemMessage(w, 61, CB_SETCURSEL, context, 0);
    EnableWindow(GetDlgItem(w,66),windows[context]>=0);
    put(w,64,L10N("填写 Chat Completions 全址和密钥后可识别模型。",
                  "Enter the full Chat Completions URL and key to list models."));
    show_limit(w,0);
    if (p==&candidate) erase(&candidate,sizeof(candidate));
}

static int read_profile(HWND w)
{
    char *url = read_edit(w, 21), *model = read_edit(w, 22), *key = read_edit(w, 23);
    const char *error = NULL;
    const unsigned char *c;
    int i, effort=selection(w,60), context=selection(w,61);
    if (!url || !model || !key) error = L10N("无法读取连接信息。", "Could not read the connection settings.");
    else if (effort<0 || effort>=EFFORT_COUNT || context<0 || context>=WINDOW_COUNT)
        error = L10N("请选择推理强度和上下文窗口。", "Select a reasoning level and context window.");
    else if (strlen(url) >= sizeof(candidate.url) || !valid_url(url))
        error = L10N("请填写完整的 HTTPS 接口地址，不能含密钥、查询参数或片段。",
            "Enter the full HTTPS endpoint without credentials, query parameters or fragments.");
    else if (!*model || strlen(model) >= sizeof(candidate.model))
        error = L10N("请填写模型 ID，最长 255 个 UTF-8 字节。", "Enter a model ID of up to 255 UTF-8 bytes.");
    else if (strlen(key) >= sizeof(candidate.key)) error = L10N("API 密钥过长。", "The API key is too long.");
    if (!error) {
        for (c = (const unsigned char *)model; *c; ++c)
            if (*c <= 32 || *c == 127) error = L10N("模型 ID 不能含空格或控制字符。",
                "Remove spaces and control characters from the model ID.");
        for (c = (const unsigned char *)key; *c; ++c)
            if (*c <= 32 || *c >= 127) error = L10N("请检查密钥中的空格或非英文字符。",
                "Use printable ASCII characters without spaces for the API key.");
    }
    if (!error) {
        strcpy(candidate.url, url);
        strcpy(candidate.model, model);
        strcpy(candidate.key, key);
        strcpy(candidate.effort, efforts[effort]);
        candidate.context = windows[context];
        candidate.model_limit = window_limit(w,url,model_index(w,model));
        candidate.compress = IsDlgButtonChecked(w,66) == BST_CHECKED;
        candidate.delegate = IsDlgButtonChecked(w, 62) == BST_CHECKED;
        candidate.tools = IsDlgButtonChecked(w, 24) == BST_CHECKED;
        if (!model_preferences(&candidate,1))
            warn(w,L10N("本次设置已生效，但未能安全保存偏好。请检查目录权限及地址中是否包含密钥。",
                "Settings applied for this session only. Check folder access and remove credentials from the URL."));
        for (i = 0; i < count; ++i)
            if (!strcmp(recent[i].url, url) && !strcmp(recent[i].model, model)) break;
        if (i == MAX_RECENT) --i;
        else if (i == count) ++count;
        if (i) memmove(recent + 1, recent, i * sizeof(Profile));
        memcpy(recent, &candidate, sizeof(Profile));
        erase(&candidate, sizeof(candidate));
    }
    if (key) erase(key, strlen(key));
    free(key); free(url); free(model);
    if (error) warn(w, error);
    return !error;
}

/* The worker never receives an HWND. The dialog and the thread each own a
   reference, so closing during DNS lookup is safe and never blocks the UI. */
typedef struct ModelLookup {
    Job request;
    char *result;
    volatile LONG refs;
    int ok;
} ModelLookup;
static ModelLookup *lookup;
static HANDLE model_thread;

static void drop_lookup(ModelLookup *m)
{
    if (!InterlockedDecrement(&m->refs)) {
        if (m->request.cancel) CloseHandle(m->request.cancel);
        free(m->result);
        erase(m,sizeof(*m));
        free(m);
    }
}

static DWORD WINAPI lookup_worker(LPVOID arg)
{
    ModelLookup *m=arg;
    m->ok=list_models(&m->request,&m->result);
    erase(m->request.key,sizeof(m->request.key));
    drop_lookup(m);
    return 0;
}

static void model_controls(HWND w,int waiting)
{
    int i;
    for (i=20;i<=23;++i) EnableWindow(GetDlgItem(w,i),!waiting);
    EnableWindow(GetDlgItem(w,IDOK),!waiting);
    put(w,63,waiting ? L10N("停止(&L)","Stop &list") : L10N("识别模型(&L)","&List models"));
}

static void end_lookup(HWND w,int display)
{
    ModelLookup *m=lookup;
    char *s,*e,*typed;
    int added=0,i=0;
    if (!m) return;
    lookup=NULL;
    KillTimer(w,63);
    if (!display) SetEvent(m->request.cancel);
    CloseHandle(model_thread);
    model_thread=NULL;
    if (display) {
        model_controls(w,0);
        if (WaitForSingleObject(m->request.cancel,0)==WAIT_OBJECT_0)
            put(w,64,L10N("已停止识别。","Lookup stopped."));
        else if (m->ok!=1 || !m->result)
            put(w,64,m->result ? m->result : L10N("识别失败，可手填模型 ID。","Lookup failed. Enter a model ID."));
        else {
            typed=read_edit(w,22);
            strcpy(source_url,m->request.url);
            listed=1;
            SendDlgItemMessage(w,22,CB_RESETCONTENT,0,0);
            for (s=m->result;s;s=e) {
                int index;
                e=strchr(s,'\n');
                if (e) *e++=0;
                index=add_item(w,22,s);
                if (index>=0) {
                    SendDlgItemMessage(w,22,CB_SETITEMDATA,index,m->request.model_limits[i]);
                    ++added;
                }
                ++i;
            }
            if (typed) put(w,22,typed);
            free(typed);
            show_limit(w,0);
            put(w,64,added ? L10N("已识别模型。请从列表选择或手填 ID。","Models found. Select one or enter an ID.") :
                L10N("无法显示模型列表，可手填 ID。","Cannot display models. Enter an ID."));
            if (added) {
                SetFocus(GetDlgItem(w,22));
                SendDlgItemMessage(w,22,CB_SHOWDROPDOWN,TRUE,0);
            }
        }
    }
    drop_lookup(m);
}

static void begin_lookup(HWND w)
{
    char *url=read_edit(w,21),*key=read_edit(w,23);
    ModelLookup *m=calloc(1,sizeof(*m));
    const char *error=L10N("无法启动模型识别。","Cannot start model lookup.");
    if (!url || !key || !m) goto done;
    if (!valid_url(url) || strlen(key)>=sizeof(m->request.key)) {
        error=L10N("请检查完整接口地址和密钥。","Check the full URL and key."); goto done;
    }
    strcpy(m->request.url,url); strcpy(m->request.key,key);
    m->request.cancel=CreateEvent(NULL,TRUE,FALSE,NULL);
    if (!m->request.cancel || !SetTimer(w,63,100,NULL)) goto done;
    m->refs=2;
    model_thread=CreateThread(NULL,0,lookup_worker,m,0,NULL);
    if (!model_thread) { KillTimer(w,63); goto done; }
    lookup=m;
    m=NULL;
    model_controls(w,1);
    error=L10N("正在从当前服务获取模型列表…","Requesting model IDs from this provider...");
done:
    if (m) { m->refs=1; drop_lookup(m); }
    if (key) erase(key,strlen(key));
    free(key); free(url);
    put(w,64,error);
}

static INT_PTR CALLBACK settings_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    static const char *const labels[] = {"服务商默认","低 (low)","中 (medium)","高 (high)",
        "很高 (xhigh)","最高 (max)","关闭 (none)"};
    static const char *const sizes[]={"Auto","8K","16K","32K","64K","128K","256K","512K","1M","No history"};
    int i, id = LOWORD(wp), code = HIWORD(wp);
    char *name;
    (void)lp;
    if (msg == WM_INITDIALOG) {
        local_font(w);
        add_item(w, 20, L10N("新建连接", "New connection"));
        for (i = 0; i < count; ++i) {
            name = join(recent[i].model, "  -  ", recent[i].url, NULL);
            add_item(w, 20, name);
            free(name);
        }
        add_item(w, 21, DEFAULT_URL);
        add_item(w, 21, "https://api.openai.com/v1/chat/completions");
        for (i=0; i<EFFORT_COUNT; ++i)
            if (add_item(w,60,L10N(labels[i],i ? efforts[i] : "Provider default")) != i) goto unavailable;
        for (i=0; i<WINDOW_COUNT; ++i) {
            const char *label=windows[i]==0 ? L10N("自动","Auto") :
                windows[i]<0 ? L10N("不带历史","No history") : sizes[i];
            if (add_item(w,61,label) != i) goto unavailable;
        }
        SendDlgItemMessage(w, 21, CB_LIMITTEXT, 2047, 0);
        SendDlgItemMessage(w, 22, CB_LIMITTEXT, 255, 0);
        SendDlgItemMessage(w, 23, EM_SETLIMITTEXT, 511, 0);
        SendDlgItemMessage(w, 20, CB_SETCURSEL, count ? 1 : 0, 0);
        load_profile(w, count ? 1 : 0);
        return TRUE;
unavailable:
        warn(w,L10N("无法显示完整的模型选项。","Could not load all model settings."));
        EndDialog(w,IDCANCEL);
        return TRUE;
    }
    if (msg==WM_TIMER && wp==63 && lookup) {
        if (WaitForSingleObject(model_thread,0)==WAIT_OBJECT_0) end_lookup(w,1);
        return TRUE;
    }
    if (msg==WM_DESTROY) { end_lookup(w,0); return FALSE; }
    if (msg==WM_CLOSE || (msg==WM_COMMAND && id==IDCANCEL)) {
        end_lookup(w,0);
        put(w,23,"");
        EndDialog(w,IDCANCEL);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (id==63 && code==BN_CLICKED) {
        if (lookup) {
            SetEvent(lookup->request.cancel);
            put(w,64,L10N("正在停止识别…","Stopping lookup..."));
        } else begin_lookup(w);
        return TRUE;
    }
    if (lookup) return TRUE;
    if (id == 20 && code == CBN_SELCHANGE) load_profile(w, selection(w, 20));
    if (id == 21 && (code == CBN_SELCHANGE || code == CBN_EDITCHANGE)) {
        put(w,23,"");
        source_url[0]=0;
        put(w,64,L10N("可用新地址重新识别模型。","List models again for the new URL."));
        show_limit(w,0);
    }
    if (id==22 && (code==CBN_SELCHANGE || code==CBN_EDITCHANGE))
        show_limit(w,code==CBN_SELCHANGE);
    if (id==61 && code==CBN_SELCHANGE) EnableWindow(GetDlgItem(w,66),selection(w,61)!=WINDOW_COUNT-1);
    if (id == IDOK && read_profile(w)) { put(w,23,""); EndDialog(w,id); }
    return TRUE;
}

static INT_PTR CALLBACK approval_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_INITDIALOG) {
        local_font(w);
        const Preview *p = (const Preview *)lp;
        char *body = lines(p->body), *copy = NULL;
        SendDlgItemMessage(w, 31, EM_SETLIMITTEXT, 120000, 0);
        if (body && *body && preview_supported(body) && put(w, 30, p->title) && put(w, 31, body)) copy = read_edit(w, 31);
        /* A lossy ANSI conversion or an old EDIT control truncation must fail closed. */
        if (!copy || strcmp(copy, body)) {
            EnableWindow(GetDlgItem(w, IDOK), FALSE);
            warn(w, L10N("操作内容无法完整显示，本次操作已阻止。",
                "Action blocked. The complete preview could not be displayed."));
            EndDialog(w, IDCANCEL);
        } else SetFocus(GetDlgItem(w, IDCANCEL));
        free(body); free(copy);
        return FALSE;
    }
    if (msg == WM_CLOSE) { EndDialog(w, IDCANCEL); return TRUE; }
    if (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        EndDialog(w, LOWORD(wp));
        return TRUE;
    }
    return FALSE;
}

static int approve(const char *title, const char *preview)
{
    Preview p;
    if (!title || !preview) return 0;
    p.title = title;
    p.body = preview;
    return DialogBoxParam(app, MAKEINTRESOURCE(use_english ? 203 : 103), job.owner, approval_proc, (LPARAM)&p) == IDOK;
}

/* One serial worker. Messages contain no addresses. The worker owns both
   strings until the UI consumes its notification and signals acknowledged. */
static HANDLE acknowledged;
static Preview notice;
static volatile LONG pending;
static int granted;

static int dispatch(Job *j, const char *title, const char *text)
{
    if (j != &job || !j->owner || !text || WaitForSingleObject(j->cancel, 0) != WAIT_TIMEOUT) return 0;
    notice.title = title;
    notice.body = text;
    InterlockedExchange(&pending, 1);
    if (!PostMessage(j->owner, UI_NOTICE, 0, 0)) {
        InterlockedExchange(&pending, 0);
        return 0;
    }
    return WaitForSingleObject(acknowledged, INFINITE) == WAIT_OBJECT_0 && granted;
}

int confirm(Job *j, const char *title, const char *preview)
{
    char *body = j && preview ?
        join(L10N("结果接收方   ", "Send results to   "), j->url, "\r\n\r\n", preview, NULL) : NULL;
    int ok = title && body && dispatch(j, title, body);
    free(body);
    if (!ok && j && j->cancel) SetEvent(j->cancel);
    return ok;
}

void progress(Job *j, const char *message)
{
    dispatch(j, NULL, message);
}

static DWORD WINAPI worker(LPVOID unused)
{
    (void)unused;
    result = run_agent(&job, question, &answer);
    InterlockedExchange(&finished, 1);
    if (!PostMessage(job.owner, UI_DONE, 0, 0)) SendMessage(job.owner, UI_DONE, 0, 0);
    return 0;
}

/* Worker owns the mutable history while a request is active. Keep the last
   displayed estimate until completion. No polling and no network lookup. */
static void show_usage(void)
{
    int used,limit,percent;
    char label[180],size[32],*draft;
    const char *kind;
    if (!job.owner || busy) return;
    if (!count && !job.history.head) {
        char text[96],*input=read_edit(job.owner,17);
        wsprintfA(text,L10N("上下文   约 %d tokens   /   自动","Context   ~%d tokens   /   Auto"),estimated_tokens(input));
        free(input);
        put(job.owner,32,text);
        return;
    }
    draft=read_edit(job.owner,17);
    if (count && (!draft || !*draft) && (job.total_tokens || job.prompt_tokens)) {
        kind=job.total_tokens ? L10N("上次用量","Last use") : L10N("上次输入","Last input");
        used=job.total_tokens ? job.total_tokens : job.prompt_tokens;
    } else {
        kind=L10N("预计输入","Est. input");
        used=job.base_tokens+estimated_tokens(draft);
        if (job.context>=0) used+=job.history.tokens;
    }
    free(draft);
    if (!count) {
        wsprintfA(label,L10N("上下文  约 %d tokens  /  未设置模型","Context  ~%d tokens  /  Model not set"),used);
    } else {
        limit=context_limit(&job);
        if (limit==MAX_WINDOW) strcpy(size,"1M");
        else if (limit && !(limit%1024)) wsprintfA(size,"%dK",limit/1024);
        else wsprintfA(size,"%d",limit);
        percent=used>limit ? 101 : used*100/limit;
        wsprintfA(label,L10N("上下文   %s  %d / %s tokens   %s%d%%","Context   %s  %d / %s tokens   %s%d%%"),
            kind,used,size,percent>100 ? ">" : (!percent && used ? "<" : ""),
            percent>100 ? 100 : (!percent && used ? 1 : percent));
    }
    put(job.owner,32,label);
}

static void status(void)
{
    int mode = selection(job.owner, 15);
    put(job.owner, 19, !job.tools ? L10N("仅对话。启用工具并选择工作目录后，可操作文件和软件。",
        "Chat only. Enable tools and choose a folder to work with local files.") :
        mode == 2 ? L10N("本轮可自动编译、运行程序或脚本和访问目录外文件。",
            "Programs, scripts and outside files allowed for one turn.") :
        mode == 1 ? L10N("工作目录内可自动读写并回传结果。其他操作逐项确认。",
            "File access in this folder is automatic. Other actions require approval.") :
        L10N("所有本地操作逐项确认。工具结果会发送给所选服务。", "Confirm each action. Tool results go to your provider."));
}

static int folded;
static int side_count;
static char side_ids[CHAT_PAGE][9];
static void layout(HWND w);

static void select_chat(void)
{
    int i;
    for(i=0;i<side_count;i++) if(!strcmp(side_ids[i],chat_id)) break;
    SendDlgItemMessage(job.owner,27,LB_SETCURSEL,i<side_count?(WPARAM)i:(WPARAM)-1,0);
    EnableWindow(GetDlgItem(job.owner,31),!busy && !!chat_id[0]);
}

static void set_busy(int value)
{
    static const int ids[] = { IDOK, 11, 12, 13, 17, 25, 26, 27, 30 };
    int i;
    busy = value;
    for (i = 0; i < 9; ++i) EnableWindow(GetDlgItem(job.owner, ids[i]), !busy);
    EnableWindow(GetDlgItem(job.owner, 15), job.tools && !busy);
    EnableWindow(GetDlgItem(job.owner, 18), busy);
    EnableWindow(GetDlgItem(job.owner, 31), !busy && !!chat_id[0]);
    if (busy) {
        put(job.owner, 19, L10N("处理中…", "Working..."));
        /* XP can drop keyboard accelerators after disabling the focused edit. */
        SetFocus(GetDlgItem(job.owner, 18));
    }
    else { status(); show_usage(); SetFocus(GetDlgItem(job.owner, 17)); }
}

static void start_over(int keep_chat)
{
    char *name;
    if (!keep_chat) {
        chat_id[0] = 0;
        select_chat();
        reset_history(&job);
    }
    job.mode = 0;
    job.tools = count && recent[0].tools && job.root[0];
    strcpy(job.effort, count ? recent[0].effort : "");
    job.context = count ? recent[0].context : 0;
    job.model_limit = count ? recent[0].model_limit : 0;
    job.compress = !count || recent[0].compress;
    job.delegate = count && recent[0].delegate;
    job.prompt_tokens=job.total_tokens=0;
    job.base_tokens=count ? context_base(&job) : 0;
    SendDlgItemMessage(job.owner, 15, CB_SETCURSEL, 0, 0);
    if (job.root[0]) SetDlgItemText(job.owner, 14, job.root);
    else put(job.owner, 14, L10N("未选择工作目录", "No folder selected"));
    if (!count) {
        put(job.owner, 10, L10N("尚未设置模型", "No model configured"));
        if (!keep_chat)
            put(job.owner, 16, L10N(
                "点“模型设置”，填写接口、模型 ID 和密钥，即可发送消息。\r\n"
                "先选择“工作目录”，即可处理文档、制作网页、编译 C 程序或运行脚本。\r\n\r\n"
                "对话默认加密保存在“我的文档”。按 Alt+G 设置，按 Alt+H 管理对话。",
                "Open Model to enter the endpoint, model ID and API key.\r\n"
                "Choose a folder to work with documents, web pages, C programs or scripts.\r\n\r\n"
                "Encrypted chats default to My Documents. Use Settings (Alt+G) or History (Alt+H)."));
    } else {
        strcpy(job.url, recent[0].url);
        strcpy(job.model, recent[0].model);
        erase(job.key, sizeof(job.key));
        strcpy(job.key, recent[0].key);
        name = join(job.model, "  -  ", job.url, NULL);
        put(job.owner, 10, name);
        free(name);
        if (!keep_chat)
            put(job.owner, 16, job.tools ?
                L10N("已启用本地工具。按 Alt+S 发送任务。", "Local tools enabled. Press Alt+S to send a task.") :
                L10N("仅对话。按 Alt+S 发送消息。", "Chat only. Press Alt+S to send a message."));
    }
    set_busy(0);
}

static void configure(void)
{
    int keep = !count && chat_id[0];
    INT_PTR r = DialogBox(app, MAKEINTRESOURCE(use_english ? 202 : 102), job.owner, settings_proc);
    if (r == IDOK) {
        /* Tuning the current connection need not discard its transcript. */
        if ((chat_id[0] || job.history.head) && !strcmp(job.url,recent[0].url) &&
            !strcmp(job.model,recent[0].model) && !strcmp(job.key,recent[0].key)) keep=1;
        start_over(keep);
    }
    else if (r == -1) warn(job.owner, L10N("无法打开模型设置。", "Could not open model settings."));
}

static void choose_root(void)
{
    BROWSEINFO info;
    LPITEMIDLIST item;
    static TCHAR display[MAX_PATH], path[MAX_PATH];
    TCHAR *title = to_native(L10N("选择专用的本地工作目录。切换目录会新开对话，旧记录可在对话目录中打开。",
        "Choose a local folder. Changing folders starts a new chat. Open History to return to an earlier chat."));
    memset(&info, 0, sizeof(info));
    info.hwndOwner = job.owner;
    info.pszDisplayName = display;
    info.lpszTitle = han_mode==1 ? TEXT("Select a local workspace. Changing folders starts a new chat.") : title;
    info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_EDITBOX;
    item = SHBrowseForFolder(&info);
    free(title);
    if (!item) return;
    if (SHGetPathFromIDList(item, path) && valid_root(path)) {
        int keep = chat_id[0] && (!job.root[0] || !lstrcmpi(job.root, path));
        memcpy(job.root, path, (lstrlen(path) + 1) * sizeof(TCHAR));
        start_over(keep);
    } else warn(job.owner, L10N("请选择有效的本地工作目录，不能使用网络路径或重解析点。",
        "Choose a valid local folder. Network paths and reparse points are blocked."));
    CoTaskMemFree(item);
}

static void restore_minimum(void)
{
    if (job.mode == 2) SendDlgItemMessage(job.owner, 15, CB_SETCURSEL, 0, 0);
    job.mode = 0;
}

/* Keep the display bounded separately from the model context. */
typedef struct Replay {
    Job state;
    char visible[51001];
    size_t used;
    int omitted;
} Replay;

static void replay_pair(const char *q, const char *a, void *data)
{
    Replay *r = data;
    char *line = join(L10N("我    ", "You    "), q, L10N("\r\n\r\n助手    ", "\r\n\r\nAssistant    "),
                      a, "\r\n\r\n", NULL);
    size_t length, cap = sizeof(r->visible) - 1;
    remember(&r->state, q, a);
    if (!line) { r->omitted = 1; return; }
    length = strlen(line);
    if (length > cap) {
        length = cap;
        while (((unsigned char)line[length] & 0xc0) == 0x80) --length;
        r->omitted = 1;
    }
    if (r->used + length > cap) {
        size_t skip = r->used + length - cap;
        while (skip < r->used && r->visible[skip-1] != '\n') ++skip;
        memmove(r->visible, r->visible + skip, r->used - skip);
        r->used -= skip;
        r->omitted = 1;
    }
    memcpy(r->visible + r->used, line, length);
    r->used += length;
    r->visible[r->used] = 0;
    free(line);
}

static int reopen(const char *id)
{
    Replay *r = calloc(1, sizeof(*r));
    if (!r || !chat_load(id, replay_pair, r)) {
        if (r) reset_history(&r->state);
        free(r);
        return 0;
    }
    reset_history(&job);
    job.history=r->state.history;
    strcpy(chat_id, id);
    job.mode = 0;
    SendDlgItemMessage(job.owner, 15, CB_SETCURSEL, 0, 0);
    put(job.owner, 16, r->omitted ? L10N("（记录较长，显示部分内容）",
        "(Long chat. Only part of the conversation is shown.)") : L10N("已打开本机对话", "Opened a saved chat"));
    append("", r->visible);
    put(job.owner, 17, "");
    status();
    show_usage();
    free(r);
    return 1;
}

static ChatEntry page[CHAT_PAGE];
static int rows,archived,ungrouped;
static char group_filter[96];

static char *entry_name(ChatEntry *e)
{
    return join(e->pinned?"* ":"",*e->group?"[":"",e->group,*e->group?"] ":"",e->title,NULL);
}
static void sidebar(void)
{
    int i,more=0,n=chats_list(page,NULL,&more);
    HWND w=job.owner;
    SendDlgItemMessage(w,27,LB_RESETCONTENT,0,0);
    side_count=0;
    for(i=0;i<n;i++) {
        char *label=entry_name(&page[i]);
        TCHAR *s=label?to_transcript(label):NULL;
        free(label);
        if(s && SendDlgItemMessage(w,27,LB_ADDSTRING,0,(LPARAM)s)==side_count)
            strcpy(side_ids[side_count++],page[i].id);
        free(s);
    }
    put(w,29,n<0?L10N("历史不可用","History unavailable"):
        n?L10N("最近对话","Recent chats"):L10N("暂无对话","No chats yet"));
    erase(page,sizeof(page));
    select_chat();
}

static void show_selection(HWND w)
{
    int index=(int)SendDlgItemMessage(w,40,LB_GETCURSEL,0,0),i;
    ChatEntry *e=index>=0 && index<rows ? page+index : NULL;
    for(i=48;i<=52;i++) EnableWindow(GetDlgItem(w,i),e!=NULL);
    put(w,48,e?e->title:"");
    put(w,49,e?e->group:"");
    put(w,51,e&&e->pinned?L10N("取消置顶","Unpin"):L10N("置顶","Pin"));
    put(w,52,archived?L10N("取消归档","Restore"):L10N("归档","Archive"));
}

static void show_chats(HWND w, int older,const char *select_id)
{
    int more = 0, i, selected=0;
    char stamp[40];
    rows = chats_filter(page,older && rows>0?&page[rows-1]:NULL,&more,archived,
                        ungrouped?"":*group_filter?group_filter:NULL);
    SendDlgItemMessage(w, 40, LB_RESETCONTENT, 0, 0);
    for (i = 0; i < rows; ++i) {
        SYSTEMTIME st;
        FILETIME local;
        TCHAR *label;
        char *line,*title;
        if(select_id && !strcmp(select_id,page[i].id)) selected=i;
        if(*page[i].group) {
            TCHAR *group=to_native(page[i].group);
            if(group && SendDlgItemMessage(w,46,CB_FINDSTRINGEXACT,(WPARAM)-1,(LPARAM)group)==CB_ERR &&
               SendDlgItemMessage(w,46,CB_GETCOUNT,0,0)<256) add_item(w,46,page[i].group);
            free(group);
        }
        stamp[0] = 0;
        if (FileTimeToLocalFileTime(&page[i].updated, &local) && FileTimeToSystemTime(&local, &st))
            wsprintfA(stamp, "%04u-%02u-%02u  %02u:%02u    ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
        title=entry_name(page+i);
        line = title?join(stamp,title,NULL):NULL;
        free(title);
        label = line ? to_transcript(line) : NULL;
        free(line);
        if (!label || SendDlgItemMessage(w, 40, LB_ADDSTRING, 0, (LPARAM)label) != i) {
            free(label);
            rows = -1;
            SendDlgItemMessage(w, 40, LB_RESETCONTENT, 0, 0);
            break;
        }
        free(label);
    }
    put(w, 44, rows < 0 ? L10N("无法读取本机记录，请检查应用数据目录。",
        "Cannot read chat history. Check the application data folder.") :
        !rows ? L10N("本视图暂无对话。","No chats in this view.") :
        L10N("最后更新     双击或选中后点“打开”", "Last updated     Double-click a chat or select it and click Open."));
    if (rows > 0) SendDlgItemMessage(w, 40, LB_SETCURSEL, selected, 0);
    show_selection(w);
    EnableWindow(GetDlgItem(w, IDOK), rows > 0);
    EnableWindow(GetDlgItem(w, 41), rows > 0);
    EnableWindow(GetDlgItem(w, 42), older);
    EnableWindow(GetDlgItem(w, 43), rows > 0 && more);
}

static INT_PTR CALLBACK chats_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    int id = LOWORD(wp), sel;
    (void)lp;
    if (msg == WM_INITDIALOG) {
        local_font(w);
        archived=ungrouped=0;group_filter[0]=0;
        add_item(w,45,L10N("当前对话","Active"));
        add_item(w,45,L10N("已归档","Archived"));
        add_item(w,46,L10N("所有分组","All groups"));
        add_item(w,46,L10N("未分组","Ungrouped"));
        SendDlgItemMessage(w,45,CB_SETCURSEL,0,0);
        SendDlgItemMessage(w,46,CB_SETCURSEL,0,0);
        SendDlgItemMessage(w,46,CB_LIMITTEXT,95,0);
        SendDlgItemMessage(w,48,EM_SETLIMITTEXT,191,0);
        SendDlgItemMessage(w,49,EM_SETLIMITTEXT,95,0);
        show_chats(w,0,chat_id);
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && id == IDCANCEL)) {
        EndDialog(w, IDCANCEL); return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if(id==45 && HIWORD(wp)==CBN_SELCHANGE){
        archived=selection(w,45)==1;
        show_chats(w,0,NULL);
        return TRUE;
    }
    if(id==47 || (id==46 && HIWORD(wp)==CBN_SELENDOK)) {
        int index=selection(w,46);
        char *value=read_edit(w,46);
        if(index>=2){
            TCHAR selected[100];
            if(SendDlgItemMessage(w,46,CB_GETLBTEXT,index,(LPARAM)selected)!=CB_ERR){
                free(value);value=to_utf8(selected);
            }
        }
        if(value && strlen(value)<sizeof(group_filter)){
            ungrouped=index==1;
            strcpy(group_filter,index==0 || index==1?"":value);
            show_chats(w,0,NULL);
        }
        free(value);
        return TRUE;
    }
    if(id==40 && HIWORD(wp)==LBN_SELCHANGE){ show_selection(w);return TRUE; }
    if (id == 42 || id == 43) { show_chats(w, id == 43,NULL); return TRUE; }
    sel = (int)SendDlgItemMessage(w, 40, LB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= rows) return FALSE;
    if(id==50 || id==51 || id==52) {
        ChatEntry e=page[sel];
        if(id==50) {
            char *title=read_edit(w,48),*group=read_edit(w,49);
            if(!title || !*title || !group || strlen(title)>=sizeof(e.title) || strlen(group)>=sizeof(e.group)){
                free(title);free(group);
                warn(w,L10N("请填入较短的标题和分组名。","Enter a brief title and group name."));
                return TRUE;
            }
            strcpy(e.title,title);strcpy(e.group,group);
            free(title);free(group);
        } else if(id==51) e.pinned=!e.pinned;
        else e.archived=!e.archived;
        if(!chat_set(&e)) warn(w,L10N("无法更新对话信息。","Could not update this chat."));
        else {
            if(id==52 && e.archived && !strcmp(e.id,chat_id)) start_over(0);
            show_chats(w,0,e.id);
        }
    } else if (id == IDOK || (id == 40 && HIWORD(wp) == LBN_DBLCLK)) {
        if (reopen(page[sel].id)) EndDialog(w, IDOK);
        else warn(w, L10N("无法完整读取此记录。当前对话未改变。",
            "Could not read the entire chat. Your current chat is unchanged."));
    } else if (id == 41) {
        TCHAR *note = to_native(L10N("删除选中的本机记录？此操作无法撤销。",
            "Delete the selected chat from this computer? This cannot be undone."));
        int yes = note && seed_message(w, note, _T("AlwaysOn AI"), MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) == IDYES;
        free(note);
        if (yes) {
            if (!chat_delete(page[sel].id)) warn(w, L10N("删除失败，请检查文件权限。",
                "Could not delete this chat. Check file permissions."));
            else if (!strcmp(chat_id, page[sel].id)) { start_over(0); put(job.owner, 17, ""); }
            show_chats(w, 0,NULL);
        }
    }
    return TRUE;
}

static int save_turn(void)
{
    int i;
    for (i = 0; i < count; ++i)
        if (*recent[i].key && (strstr(question, recent[i].key) || strstr(answer, recent[i].key)))
            return 0;
    return chat_save(chat_id, question, answer);
}

static void begin_turn(void)
{
    HANDLE thread;
    char *root, *detail;
    const unsigned char *p;
    int ok;
    question = read_edit(job.owner, 17);
    if (!question) { warn(job.owner, L10N("无法读取输入内容。", "Could not read your message.")); return; }
    p = (const unsigned char *)question;
    while (*p && *p <= 32) ++p;
    if (!*p) goto quit;
    if (!count) configure();
    if (!count) goto quit;
    job.mode = job.tools ? selection(job.owner, 15) : 0;
    if (job.mode != 1 && job.mode != 2) job.mode = 0;
    if (job.mode == 2) {
        root = to_utf8(job.root);
        detail = root ? join(job.url, "\r\n", root, "\r\n\r\n",
            L10N(
                "本轮自动批准全部已注册工具，包括工作目录外文件读写、编译 C、运行生成的程序和脚本。"
                "程序和脚本拥有当前用户权限，可以修改文件、联网或启动程序。"
                "工具结果将发给服务商。仅在信任服务商和本次输入时继续。",
                "All tools are approved this turn including compiling C, running programs, scripts and accessing files outside this folder. "
                "Programs run as you and can change files, access the network and start programs. "
                "Tool results go to your provider. Continue only if you trust the provider and the input."), NULL) : NULL;
        ok = approve(L10N("仅本轮开放完全权限", "Full access for this turn only"), detail);
        free(root); free(detail);
        if (!ok) { restore_minimum(); status(); goto quit; }
    }
    ResetEvent(job.cancel);
    set_busy(1);
    thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (!thread) {
        restore_minimum();
        set_busy(0);
        warn(job.owner, L10N("无法启动工作线程。", "Could not start the worker thread."));
        goto quit;
    }
    CloseHandle(thread);
    put(job.owner, 17, "");
    append(L10N("我    ", "You    "), question);
    return;
quit:
    free(question); question = NULL;
}

static void finish_turn(void)
{
    restore_minimum();
    if (!closing) {
        if (result < 0 || WaitForSingleObject(job.cancel, 0) == WAIT_OBJECT_0) {
            append("", L10N("已停止。已执行的操作仍然有效。", "Stopped. Completed actions remain in effect."));
            put(job.owner, 17, question);
        } else {
            append(result ? L10N("助手    ", "Assistant    ") : L10N("未完成    ", "Failed    "),
                   answer ? answer : L10N("未收到有效响应。", "No valid response received."));
            if (result == 1 && answer) {
                if(save_turn()) sidebar();
                else append("", L10N("本轮未保存。请检查 Windows 账户加密支持、对话目录权限和消息中是否包含密钥。",
                    "Not saved. Check Windows data protection, chat folder permissions and messages containing API keys."));
            }
            if (!result) put(job.owner, 17, question);
        }
    }
    free(answer); answer = NULL;
    free(question); question = NULL;
    if (closing) EndDialog(job.owner, 0);
    else set_busy(0);
}

static void place(HWND w, int id, int x, int y, int width, int height)
{
    RECT r;
    r.left = x; r.top = y; r.right = width; r.bottom = height;
    MapDialogRect(w, &r);
    MoveWindow(GetDlgItem(w, id), r.left, r.top, r.right, r.bottom, TRUE);
}

static void layout(HWND w)
{
    RECT unit = {0,0,400,400}, box;
    int x, y, side, left, top, compactMode, input;
    if (!MapDialogRect(w, &unit) || !GetClientRect(w, &box) || !unit.right || !unit.bottom) return;
    x = box.right * 400 / unit.right;
    y = box.bottom * 400 / unit.bottom;
    compactMode=folded || x<316;
    side=x/4;
    if(side>145) side=145;
    if(side<85) side=85;
    left=compactMode?6:side+12;
    top=compactMode?86:left;
    input=y>300?54:38;
    ShowWindow(GetDlgItem(w,27),compactMode?SW_HIDE:SW_SHOW);
    ShowWindow(GetDlgItem(w,29),compactMode?SW_HIDE:SW_SHOW);
    put(w,28,compactMode?">":"<");
    place(w,28,6,5,17,16);
    place(w,12,26,5,compactMode?56:side-20,16);
    place(w,29,7,27,side-1,10);
    place(w,27,6,40,side,y-101);
    place(w,25,compactMode?x-218:6,compactMode?y-37:y-57,compactMode?56:side,16);
    place(w,30,compactMode?x-158:6,y-37,compactMode?56:side,16);
    place(w,13,top,5,55,16);
    place(w,14,top+58,6,x-top-175,14);
    place(w,31,x-113,5,55,16);
    place(w,26,x-54,5,48,16);
    place(w,16,left,26,x-left-6,y-85-input);
    place(w,32,left+1,y-57-input,x-left-7,13);
    place(w,17,left,y-41-input,x-left-56,input);
    place(w,1,x-52,y-41-input,46,input/2-1);
    place(w,18,x-52,y-40-input/2,46,input/2-1);
    place(w,11,left,y-37,56,16);
    place(w,10,left+60,y-34,x-left-(compactMode?282:162),12);
    place(w,15,x-98,y-36,92,84);
    place(w,19,6,y-17,x-12,15);
}

static INT_PTR CALLBACK main_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_INITDIALOG) {
        local_font(w);
        job.owner = w;
        if (add_item(w, 15, L10N("最低权限", "Ask every time")) != 0 ||
            add_item(w, 15, L10N("工作区权限", "Workspace access")) != 1 ||
            add_item(w, 15, L10N("完全权限（单轮）", "Full (one turn)")) != 2) {
            SendDlgItemMessage(w, 15, CB_RESETCONTENT, 0, 0);
            add_item(w, 15, "Ask every time");
        }
        SendDlgItemMessage(w, 16, EM_SETLIMITTEXT, 60000, 0);
        SendDlgItemMessage(w, 17, EM_SETLIMITTEXT, 8192, 0);
        layout(w);
        sidebar();
        start_over(0);
        return FALSE;
    }
    if (msg == WM_GETMINMAXINFO && job.owner) {
        MINMAXINFO *minmax = (MINMAXINFO *)lp;
        RECT r = {0,0,310,184};
        MapDialogRect(w, &r);
        minmax->ptMinTrackSize.x = r.right;
        minmax->ptMinTrackSize.y = r.bottom;
        return TRUE;
    }
    if (msg == WM_SIZE && wp != SIZE_MINIMIZED && job.owner) { layout(w); return TRUE; }
    if (msg == UI_NOTICE) {
        if (busy && InterlockedExchange(&pending, 0)) {
            granted = 0;
            if (WaitForSingleObject(job.cancel, 0) == WAIT_TIMEOUT) {
                if (notice.title) granted = approve(notice.title, notice.body);
                else append(L10N("  ·  ", "  -  "), notice.body);
            }
            SetEvent(acknowledged);
        }
        return TRUE;
    }
    if (msg == UI_DONE) {
        if (busy && InterlockedExchange(&finished, 0)) finish_turn();
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && (wp == IDCANCEL || wp == 18))) {
        if (busy) {
            if (msg == WM_CLOSE) closing = 1;
            SetEvent(job.cancel);
            put(w, 19, L10N("正在停止…", "Stopping..."));
        } else if (msg == WM_CLOSE || wp == IDCANCEL) EndDialog(w, 0);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(wp)==17 && HIWORD(wp)==EN_CHANGE) { show_usage(); return TRUE; }
    if (wp == 28) { folded=!folded; layout(w); return TRUE; }
    if (busy || !IsWindowEnabled(w)) return TRUE;
    if (wp == IDOK) begin_turn();
    else if (wp == 11) configure();
    else if (wp == 12) { put(w, 17, ""); start_over(0); }
    else if (wp == 13) choose_root();
    else if (wp == 26) preview_file(w);
    else if (wp == 30) {
        TCHAR before[MAX_PATH],after[MAX_PATH];
        int was=chat_storage(before),models=preferences(w);
        /* An existing destination may already own the old chat ID. */
        if (chat_id[0] && (!was || !chat_storage(after) || lstrcmpi(before,after))) start_over(0);
        sidebar();
        job.base_tokens=count ? context_base(&job) : 0;
        show_usage();
        if(models) configure();
    }
    else if (wp == 31 && chat_id[0]) {
        unsigned turns=0;
        int action=pick_turn(w,chat_id,&turns);
        if(action==1 || action==2) {
            char next[9]={0},*draft=read_edit(w,17);
            if(!chat_branch(chat_id,turns,action==2,next) || !reopen(next))
                warn(w,L10N("无法切换对话，请检查本机记录和磁盘空间。","Cannot switch chats. Check storage and history."));
            else if(draft) put(w,17,draft);
            free(draft);
            sidebar();
            SetFocus(GetDlgItem(w,17));
        }
    }
    else if (LOWORD(wp)==27 && HIWORD(wp)==LBN_SELCHANGE) {
        int index=(int)SendDlgItemMessage(w,27,LB_GETCURSEL,0,0);
        if(index>=0 && index<side_count && strcmp(chat_id,side_ids[index])) {
            char *draft=read_edit(w,17);
            if(!reopen(side_ids[index])) {
                select_chat();
                warn(w,L10N("无法打开此对话。","Could not open this chat."));
            } else if(draft) put(w,17,draft);
            select_chat();
            free(draft);
        }
    }
    else if (wp == 25) {
        if (DialogBox(app, MAKEINTRESOURCE(use_english ? 204 : 104), w, chats_proc) == -1) warn(w, L10N("无法打开对话目录。",
            "Could not open chat history."));
        if (rows > 0) erase(page, sizeof(page));
        sidebar();
        SetFocus(GetDlgItem(w, 17));
    }
    else if (LOWORD(wp) == 15 && HIWORD(wp) == CBN_SELCHANGE) status();
    return TRUE;
}

int ui_main(HINSTANCE instance)
{
    HRESULT initialized;
    INT_PTR rc = -1;
    app = instance;
    initialized = CoInitialize(NULL);
    job.cancel = CreateEvent(NULL, TRUE, FALSE, NULL);
    acknowledged = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (job.cancel && acknowledged)
        rc = DialogBox(app, MAKEINTRESOURCE(use_english ? 201 : 101), NULL, main_proc);
    if (rc == -1) warn(NULL, L10N("启动失败，请检查窗口资源和系统环境。",
        "Could not start the app. Check the window resources and system configuration."));
    reset_history(&job);
    if (job.cancel) CloseHandle(job.cancel);
    if (acknowledged) CloseHandle(acknowledged);
    erase(&job, sizeof(job));
    erase(recent, sizeof(recent));
    if (SUCCEEDED(initialized)) CoUninitialize();
    return rc == -1 ? 1 : 0;
}
