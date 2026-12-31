#ifndef AOA_SEED_H
#define AOA_SEED_H
#ifndef WINVER
#define WINVER 0x0500
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0500
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tchar.h>
#include <string.h>
#include <stdlib.h>

#define NET_LIMIT (512u*1024)
#define REQUEST_LIMIT (8u*1024*1024)
#define MAX_WINDOW (1024 * 1024)
extern int use_english;
#define L10N(zh,en) (use_english ? (en) : (zh))
int preview_supported(const char *s);
#define CHAT_PAGE 50
typedef struct ChatEntry {
    char id[9];
    FILETIME updated;
    char title[192];
    char group[96];
    int pinned,archived;
} ChatEntry;
typedef void (*ChatVisitor)(const char *question, const char *reply, void *data);
int chats_list(ChatEntry items[CHAT_PAGE], const ChatEntry *before, int *more);
int chat_storage(TCHAR folder[MAX_PATH]);
void chat_test_dir(const TCHAR *root);
char *seal_record(const void *plain,size_t size,size_t *length);
char *unseal_record(const void *encoded,size_t size,size_t *length);
int chats_import(const TCHAR *source,int *added);
void storage_action(HWND owner,int action);
int saved_language(void);
int preferences(HWND owner);
void local_font(HWND w);
extern int han_mode;
int han_supported(const WCHAR *w);
int seed_message(HWND w,const TCHAR *message,const TCHAR *caption,UINT flags);
int restoring_backup(void);
int chats_filter(ChatEntry items[CHAT_PAGE],const ChatEntry *before,int *more,int archived,const char *group);
int chat_set(const ChatEntry *e);
int chat_get(const char *id,ChatEntry *e);
int chat_branch(const char *id,unsigned turns,int rewind,char result[9]);
int pick_turn(HWND owner,const char *id,unsigned *turns);
int chat_save(char id[9], const char *question, const char *reply);
int chat_load(const char *id, ChatVisitor visit, void *data);
int chat_delete(const char *id);
typedef struct Exchange {
    struct Exchange *prev,*next;
    int tokens;
    const char *answer;
    char question[1];
} Exchange;
typedef struct History {
    Exchange *head,*tail;
    int tokens, summarized, omitted;
} History;
typedef struct Job {
    HWND owner;
    TCHAR root[MAX_PATH];
    int mode, tools, context, delegate;
    char effort[12];
    HANDLE cancel;
    char url[2048], model[256], key[512];
    DWORD editor_pid;
    HWND edit;
    int edit_len;
    History history;
    int model_limit,model_limits[128],compress;
    int prompt_tokens,total_tokens,base_tokens,estimated_input;
} Job;
int context_limit(const Job *j);
int estimated_tokens(const char *s);
int context_base(Job *j);
int compact_history(Job *j,int retain,int manual);
int list_models(Job *j,char **out);

char *dupstr(const char *s);
char *join(const char *s, ...);
TCHAR *to_native(const char *s);
TCHAR *to_transcript(const char *s);
char *to_utf8(const TCHAR *s);
WCHAR *from_utf8(const char *s);
char *wide_utf8(const WCHAR *w);
int utf8_valid(const char *s, int len);

int ui_main(HINSTANCE instance);
int confirm(Job *j, const char *title, const char *preview);
void progress(Job *j, const char *message);
int file_tool(Job *j, const char *name, const char *path, const char *content,
              const char *encoding, const char *oldtext, char **out);
int valid_root(const TCHAR *root);
int read_local(Job *j, const char *path, TCHAR *full, char **text);
int desktop_tool(Job *j, const char *name, const char *app, const char *path,
                 const char *text, char **out);
#ifdef SEED_C
int compile_c(Job *j, const char *path, const char *action, const char *arch, char **out);
char *next_program(Job *j, const char *source);
int save_program(Job *j, const char *path, const char *data, DWORD size);
#endif
int run_child(Job *j, const TCHAR *exe, TCHAR *command, const TCHAR *cwd,
              int script, char **out);
int source_preview_ok(const WCHAR *p);
int office_create(const char *kind,const char *content,void **data,size_t *size);
char *office_read(const char *kind,const void *data,size_t size);
char *web_check(const char *html);
char *web_preview(const char *html);
char *local_preview(const TCHAR *full,int *kind);
char *local_source(const TCHAR *full);
int save_preview_copy(const TCHAR *full,const char *content,int kind);
void preview_file(HWND owner);
char *global_instructions(void);
int instructions_tool(Job *j,const char *name,const char *content,char **out);
void edit_instructions(HWND owner);
int document_tool(Job *j,const char *name,const char *path,const char *content,char **out);
int valid_url(const char *url);
int http_request(Job *j, const char *json, char **out);
int http_completion(Job *j,const char *json,char **out,int *overflow);
int run_agent(Job *j, const char *question, char **out);
void remember(Job *j, const char *question, const char *answer);
void reset_history(Job *j);
#endif
