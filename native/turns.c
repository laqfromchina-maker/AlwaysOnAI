#include "seed.h"

/* A single UI-thread modal picker. Keep just one page of short previews.
   Paging scans the file again, changing selection on a page never does. */
#define TURN_PAGE 24u
typedef struct TurnRow {
    char title[144], text[2048];
} TurnRow;
typedef struct Picker {
    const char *id;
    unsigned before, total, begin, end, keep;
    TurnRow rows[TURN_PAGE];
} Picker;

static char *excerpt(char *d, const char *s, int room, int one_line)
{
    while (*s && room >= 8) {
        if (*s=='\r' || *s=='\n') {
            if (*s=='\r' && s[1]=='\n') ++s;
            ++s;
            if (one_line) { *d++=' '; --room; }
            else { *d++='\r'; *d++='\n'; room-=2; }
        } else {
            do { *d++=*s++; --room; } while (room>4 && ((unsigned char)*s & 0xc0)==0x80);
        }
    }
    if (*s) { memcpy(d,"...",3); d+=3; }
    *d=0;
    return d;
}

static void collect_turn(const char *question, const char *answer, void *data)
{
    Picker *p=data;
    unsigned i=p->total++;
    TurnRow *r;
    char *d;
    const char *label;
    if (p->before && i>=p->before) return;
    r=&p->rows[i%TURN_PAGE];
    d=r->title+wsprintfA(r->title,"%u.  ",i+1);
    excerpt(d,question,124,1);
    label=L10N("我    ","You    ");
    strcpy(r->text,label);
    d=excerpt(r->text+strlen(label),question,640,0);
    label=L10N("\r\n\r\n助手    ","\r\n\r\nAssistant    ");
    strcpy(d,label);
    d+=strlen(label);
    excerpt(d,answer,(int)sizeof(r->text)-(int)(d-r->text),0);
}

static int display(HWND w, int id, const char *text)
{
    TCHAR *s=to_transcript(text);
    int ok=s && SetDlgItemText(w,id,s);
    free(s);
    return ok;
}

static void selected(HWND w, Picker *p)
{
    int i=(int)SendDlgItemMessage(w,70,LB_GETCURSEL,0,0);
    char info[160];
    p->keep=0;
    if (i>=0 && (unsigned)i<p->end-p->begin) {
        unsigned n=p->begin+(unsigned)i+1;
        wsprintfA(info,L10N("保留前 %u 轮，共 %u 轮。以下为本轮预览。",
                            "Keep turns 1 through %u of %u. Selected turn preview."),n,p->total);
        if (display(w,75,info) && display(w,71,p->rows[(n-1)%TURN_PAGE].text)) p->keep=n;
    }
    if (!p->keep) { display(w,75,L10N("无法显示此轮。","Turn unavailable.")); display(w,71,""); }
    EnableWindow(GetDlgItem(w,IDOK),p->keep!=0);
    EnableWindow(GetDlgItem(w,74),p->keep && p->keep<p->total);
}

static void load_page(HWND w, Picker *p, unsigned before)
{
    unsigned i;
    p->before=before;
    p->total=0;
    SendDlgItemMessage(w,70,LB_RESETCONTENT,0,0);
    if (!chat_load(p->id,collect_turn,p) || !p->total || before>p->total) goto fail;
    p->end=before ? before : p->total;
    p->begin=p->end>TURN_PAGE ? p->end-TURN_PAGE : 0;
    for (i=p->begin;i<p->end;++i) {
        TCHAR *s=to_transcript(p->rows[i%TURN_PAGE].title);
        int ok=s && SendDlgItemMessage(w,70,LB_ADDSTRING,0,(LPARAM)s)==(LRESULT)(i-p->begin);
        free(s);
        if (!ok) goto fail;
    }
    SendDlgItemMessage(w,70,LB_SETCURSEL,p->end-p->begin-1,0);
    EnableWindow(GetDlgItem(w,72),p->begin!=0);
    EnableWindow(GetDlgItem(w,73),p->end<p->total);
    selected(w,p);
    return;
fail:
    {
        TCHAR *error=to_native(L10N("无法读取对话轮次，当前对话未改变。",
                                    "Could not load turns. The current chat is unchanged."));
        if (error) seed_message(w,error,_T("AlwaysOn AI"),MB_ICONWARNING|MB_OK);
        free(error);
    }
    EndDialog(w,0);
}

static INT_PTR CALLBACK turns_proc(HWND w,UINT msg,WPARAM wp,LPARAM lp)
{
    static Picker *p;
    int id=LOWORD(wp);
    if (msg == WM_INITDIALOG) {
        local_font(w);
        p=(Picker *)lp;
        load_page(w,p,0);
        return TRUE;
    }
    if (msg==WM_CLOSE) { EndDialog(w,0); return TRUE; }
    if (msg!=WM_COMMAND) return FALSE;
    if (id==IDCANCEL) EndDialog(w,0);
    else if (id==70 && HIWORD(wp)==LBN_SELCHANGE) selected(w,p);
    else if (id==72 && p->begin) load_page(w,p,p->begin);
    else if (id==73 && p->end<p->total)
        load_page(w,p,p->total-p->end>TURN_PAGE ? p->end+TURN_PAGE : 0);
    else if (id==IDOK && p->keep) EndDialog(w,1);
    else if (id==74 && p->keep && p->keep<p->total) {
        char note[384];
        TCHAR *text;
        wsprintfA(note,L10N("回退到第 %u 轮？原对话的完整版本将归档保存。"
            "\r\n\r\n此操作只回退对话，不会撤销文件修改或程序操作。",
            "Roll back to turn %u? The complete original chat will be archived."
            "\r\n\r\nThis only changes the chat. File changes and program actions will not be undone."),p->keep);
        text=to_native(note);
        if (text && seed_message(w,text,_T("AlwaysOn AI"),MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)==IDYES)
            EndDialog(w,2);
        free(text);
    }
    return TRUE;
}

int pick_turn(HWND owner,const char *id,unsigned *turns)
{
    Picker *p;
    INT_PTR result;
    if (!turns) return 0;
    *turns=0;
    if (!id || !*id) return 0;
    p=calloc(1,sizeof(*p));
    if (!p) return 0;
    p->id=id;
    result=DialogBoxParam(GetModuleHandle(NULL),MAKEINTRESOURCE(use_english?207:107),
                          owner,turns_proc,(LPARAM)p);
    if (result==1 || result==2) *turns=p->keep;
    free(p);
    return *turns ? (int)result : 0;
}
