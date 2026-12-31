#include "seed.h"

/* Keep a missing file (NULL) distinct from an existing empty file ("")
   until commit. The approved snapshot also retains any leading BOM. */
int instructions_io(Job *j, const char *old, const char *next, char **out);

#define BAD_FILE L10N("无法读取全局 AGENT.md。请检查本机目录、UTF-8 编码、8 KiB 上限和文件权限。", \
                      "Cannot read the global AGENT.md. Check the local folder, UTF-8 format, 8 KiB limit and permissions.")
#define BAD_TEXT L10N("请使用不超过 8 KiB 的 UTF-8 文本。不要包含隐形控制字符或密钥。", \
                      "Use up to 8 KiB of UTF-8 text. Omit invisible control characters and API keys.")
#define SAVE_FAILED L10N("全局指令已变更或无法安全写入。请重新打开并核对。", \
                         "Instructions changed or could not be saved safely. Reopen and check the file.")

static const char *visible(const char *raw)
{
    if (!raw) return "";
    return !strncmp(raw, "\xef\xbb\xbf", 3) ? raw + 3 : raw;
}

static int acceptable(const char *s)
{
    WCHAR *w;
    int ok;
    if (!s || strlen(s) > 8192) return 0;
    w = from_utf8(s);
    ok = source_preview_ok(w);
    free(w);
    return ok;
}

static int load(char **raw)
{
    if (!instructions_io(NULL, NULL, NULL, raw)) return 0;
    if (acceptable(visible(*raw))) return 1;
    free(*raw); *raw = NULL;
    return 0;
}

char *global_instructions(void)
{
    char *raw = NULL;
    if (!load(&raw)) return NULL;
    if (!raw) return dupstr("");
    if (visible(raw) != raw) memmove(raw, raw + 3, strlen(raw + 3) + 1);
    return raw;
}

static int stopped(Job *j)
{
    return j->cancel && WaitForSingleObject(j->cancel, 0) != WAIT_TIMEOUT;
}

int instructions_tool(Job *j, const char *name, const char *content, char **out)
{
    char *raw = NULL, *preview = NULL;
    const char *error = BAD_FILE;
    int rc = 0;
    *out = NULL;
    if (stopped(j)) { rc = -1; goto done; }
    if (name && !strcmp(name, "read_instructions")) {
        *out = global_instructions();
        rc = *out != NULL;
        goto done;
    }
    if (!name || strcmp(name, "write_instructions")) goto done;
    if (!acceptable(content) || (strlen(j->key) >= 8 && strstr(content, j->key))) { error = BAD_TEXT; goto done; }
    if (!load(&raw)) goto done;
    preview = join(L10N("此修改将影响今后的所有对话。新指令会发给当前模型和子智能体。请勿保存密钥。"
                        "\r\n%APPDATA%\\AlwaysOnAI\\AGENT.md\r\n\r\n当前指令\r\n",
                        "This changes all future chats. The current model and its subagents will receive these instructions. "
                        "Do not save API keys.\r\n%APPDATA%\\AlwaysOnAI\\AGENT.md\r\n\r\nCurrent instructions\r\n"),
                   visible(raw), L10N("\r\n\r\n替换后的完整指令\r\n", "\r\n\r\nComplete replacement\r\n"),
                   content, NULL);
    if (!preview) goto done;
    /* Persistent changes always require an explicit decision, even in mode 2. */
    if (stopped(j) || confirm(j, L10N("修改全局指令", "Change global instructions"), preview) != 1 ||
        stopped(j)) { rc = -1; goto done; }
    error = SAVE_FAILED;
    rc = instructions_io(j, raw, content, out);
    if (rc == 1 && !*out) *out = dupstr(L10N("已保存全局指令，下次发送时生效。",
                                              "Global instructions saved for subsequent requests."));
done:
    free(raw); free(preview);
    if (!*out) *out = dupstr(rc < 0 ? L10N("已取消。", "Canceled.") : error);
    return rc;
}

/* A modal dialog owns this snapshot until the UI thread returns. */
static char *original;

static void warn(HWND owner, const char *message)
{
    TCHAR *s = to_transcript(message);
    if (s) seed_message(owner, s, TEXT("AlwaysOn AI"), MB_ICONWARNING | MB_OK);
    free(s);
}

static char *edit_text(HWND w)
{
    HWND edit = GetDlgItem(w, 61);
    int n = GetWindowTextLength(edit);
    TCHAR *s;
    char *text = NULL;
    if (n < 0 || n > 16384) return NULL;
    s = calloc(n + 1, sizeof(TCHAR));
    if (s && GetWindowText(edit, s, n + 1) == n) text = to_utf8(s);
    free(s);
    return text;
}

/* Check round-trip display before enabling any manual changes on Win9x. */
static int populate(HWND w)
{
    const char *s = visible(original);
    char *lines, *p, *check = NULL;
    TCHAR *native;
    int ok;
    if (!preview_supported(s)) return 0;
    p = lines = malloc(strlen(s) * 2 + 1);
    if (!lines) return 0;
    while (*s) {
        if (*s == '\r' || *s == '\n') {
            if (*s == '\r' && s[1] == '\n') ++s;
            *p++ = '\r'; *p++ = '\n';
        } else *p++ = *s;
        ++s;
    }
    *p = 0;
    native = to_native(lines);
    SendDlgItemMessage(w, 61, EM_SETLIMITTEXT, 16385, 0);
    if (native && SetDlgItemText(w, 61, native)) check = edit_text(w);
    ok = check && !strcmp(check, lines);
    free(check); free(native); free(lines);
    return ok;
}

static INT_PTR CALLBACK editor(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;
    if (msg == WM_INITDIALOG) {
        local_font(w);
        if (!populate(w)) EndDialog(w, -1);
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(w, IDCANCEL); return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
        char *text = edit_text(w), *p, *q, *error = NULL;
        Job local = {0};
        int ok = 0;
        /* Count and store LF line endings so editing a full 8 KiB Unix
           document does not fail solely because EDIT uses CRLF. */
        if (text) {
            for (p = q = text; *p; ++p) {
                if (*p == '\r' && p[1] == '\n') ++p;
                *q++ = *p;
            }
            *q = 0;
        }
        if (!acceptable(text)) warn(w, BAD_TEXT);
        else {
            ok = instructions_io(&local, original, text, &error) == 1;
            if (error || !ok) warn(w, error ? error : SAVE_FAILED);
        }
        free(error); free(text);
        if (ok) EndDialog(w, IDOK);
        return TRUE;
    }
    return FALSE;
}

void edit_instructions(HWND owner)
{
    if (!load(&original)) { warn(owner, BAD_FILE); return; }
    if (DialogBox(GetModuleHandle(NULL), MAKEINTRESOURCE(use_english ? 206 : 106), owner, editor) == -1)
        warn(owner, L10N("当前系统无法完整显示指令，文件未修改。",
                         "Cannot display all instructions on this system. File unchanged."));
    free(original); original = NULL;
}
