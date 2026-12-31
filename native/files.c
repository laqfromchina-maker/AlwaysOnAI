#include "seed.h"
#include <shlobj.h>

#define FILE_LIMIT (24 * 1024)
#define LIST_LIMIT 12000

enum { F_UTF8, F_BOM, F_GBK, F_LE, F_BE };
static const char *labels[] = { "UTF-8", "UTF-8 BOM", "GBK", "UTF-16 LE BOM", "UTF-16 BE BOM" };

typedef struct {
    TCHAR full[MAX_PATH], parent[MAX_PATH];
    char *display;
    int inside, base;
} Target;

typedef struct {
    HANDLE dirs[MAX_PATH / 2];
    int count;
} Locks;

typedef struct {
    char *bytes;
    DWORD size;
    int encoding;
    char *text;
} Snapshot;

static int cancelled(Job *j)
{
    return j->cancel && WaitForSingleObject(j->cancel, 0) != WAIT_TIMEOUT;
}

static int legacy(void)
{
#ifdef UNICODE
    return 0;
#else
#pragma warning(suppress:4996)
    return (GetVersion() & 0x80000000u) != 0;
#endif
}

static int text_ok(const char *s, int path)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!s || !utf8_valid(s, (int)strlen(s))) return 0;
    for (; *p; p++) {
        if (*p < 32 && (path || (*p != '\n' && *p != '\r' && *p != '\t'))) return 0;
        if (*p == 127 || (*p == 0xc2 && p[1] < 0xa0)) return 0;
        if (*p == 0xe2 && ((p[1] == 0x80 && ((p[2] >= 0xaa && p[2] <= 0xae) ||
            (path && p[2] >= 0x8b && p[2] <= 0x8f))) ||
            (p[1] == 0x81 && p[2] >= 0xa6 && p[2] <= 0xa9))) return 0;
        if (path && (*p == '<' || *p == '>' || *p == '"' || *p == '|' ||
            *p == '*' || *p == '?' || *p == ':')) return 0;
    }
    return 1;
}

static char upper_ascii(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }

static int valid_segment(const char *s, int len)
{
    char stem[10];
    int i = 0;
    if (!len || s[0] == ' ' || s[len-1] == ' ' || s[len-1] == '.') return 0;
    while (i < len && s[i] != '.') ++i;
    while (i && s[i-1] == ' ') --i;
    if (i >= (int)sizeof(stem)) return 1;
    stem[i] = 0;
    while (i) { --i; stem[i] = upper_ascii(s[i]); }
    if (!strcmp(stem, "CON") || !strcmp(stem, "PRN") || !strcmp(stem, "AUX") ||
        !strcmp(stem, "NUL") || !strcmp(stem, "CLOCK$") ||
        !strcmp(stem, "CONIN$") || !strcmp(stem, "CONOUT$")) return 0;
    if (!strncmp(stem, "COM", 3) || !strncmp(stem, "LPT", 3)) {
        if (stem[3] >= '0' && stem[3] <= '9' && !stem[4]) return 0;
        if (!strcmp(stem + 3, "¹") || !strcmp(stem + 3, "²") || !strcmp(stem + 3, "³")) return 0;
    }
    return 1;
}

static int absolute(const char *s)
{
    return upper_ascii(s[0]) >= 'A' && upper_ascii(s[0]) <= 'Z' && s[1] == ':' && s[2] == '\\';
}

static int valid_path(const char *s)
{
    const char *end;
    if (!absolute(s) || !text_ok(s + 3, 1)) return 0;
    s += 3;
    if (!*s) return 1;
    for (;;) {
        end = strchr(s, '\\');
        if (!valid_segment(s, end ? (int)(end - s) : (int)strlen(s))) return 0;
        if (!end) return 1;
        s = end + 1;
    }
}

static void slashes(char *s)
{
    for (; *s; s++) if (*s == '/') *s = '\\';
}

/* Work with UTF-8 until the final Win32 call boundary. A raw 0x5c can be
   the trailing byte of a Chinese character in the ANSI build. */
static int resolve(const TCHAR *base, const char *path, int listing, Target *t)
{
    char *root = to_utf8(base), *input = NULL, *p, *check = NULL;
    TCHAR *native = NULL, *q, *last;
    int ok = 0, n, i;
    if (!root || !*root) goto done;
    slashes(root);
    n = (int)strlen(root);
    while (n > 3 && root[n-1] == '\\') root[--n] = 0;
    if (!valid_path(root)) goto done;
    if (!path || !*path) {
        if (!listing) goto done;
        path = ".";
    }
    if (strlen(path) >= MAX_PATH * 4) goto done;
    input = dupstr(path);
    if (!input) goto done;
    slashes(input);
    p = input;
    if (p[0] == '\\') goto done;
    if (!strncmp(p, ".\\", 2)) p += 2;
    i = (int)strlen(p);
    if (listing && i && p[i-1] == '\\' && !(i == 3 && absolute(p))) p[--i] = 0;
    if (listing && (!*p || !strcmp(p, "."))) t->display = dupstr(root);
    else if (absolute(p)) t->display = dupstr(p);
    else t->display = join(root, n == 3 ? "" : "\\", p, NULL);
    p = t->display;
    if (!p || !valid_path(p) || (!listing && !p[3])) goto done;
    for (i = 0; i < n && upper_ascii(root[i]) == upper_ascii(p[i]); ++i) {}
    t->inside = i == n && (n == 3 || p[n] == '\\' || !p[n]);
    native = to_native(p);
    if (!native || lstrlen(native) >= MAX_PATH) goto done;
    check = to_utf8(native);
    if (!check || strcmp(p, check)) goto done;
    t->base = t->inside ? lstrlen(base) : 3;
    lstrcpy(t->full, native);
    last = native + 2;
    for (q = native + 3; *q; q = CharNext(q)) if (*q == TEXT('\\')) last = q;
    if (!listing) last[last == native + 2 ? 1 : 0] = 0;
    lstrcpy(t->parent, native);
    ok = 1;
done:
    free(native); free(check); free(root); free(input);
    return ok;
}

static void unlock_dirs(Locks *locks)
{
    while (locks->count) CloseHandle(locks->dirs[--locks->count]);
}

/* Return 2 only for a missing directory. Never create parents while previewing. */
static int lock_dirs(Target *t, Locks *locks, int create)
{
    TCHAR part[MAX_PATH], *p;
    DWORD attr, err, drive;
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE h;
    lstrcpyn(part, t->parent, 4);
    drive = GetDriveType(part);
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK) return 0;
    lstrcpy(part, t->parent);
    p = part + 3;
    while (*p) {
        while (*p && *p != TEXT('\\')) p = CharNext(p);
        if (*p) *p = 0;
        attr = GetFileAttributes(part);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) return 0;
            if (!create) return 2;
            if (p - part <= t->base || !CreateDirectory(part, NULL)) return 0;
            attr = GetFileAttributes(part);
        }
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
        if (!legacy()) {
            h = CreateFile(part, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
            if (h == INVALID_HANDLE_VALUE) return 0;
            locks->dirs[locks->count++] = h;
            if (!GetFileInformationByHandle(h, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
        }
        if (!t->parent[p - part]) break;
        *p++ = TEXT('\\');
    }
    return 1;
}

int valid_root(const TCHAR *root)
{
    Target t = {0};
    Locks locks = {0};
    int ok = root && lstrlen(root) < MAX_PATH && resolve(root, ".", 1, &t) &&
        lock_dirs(&t, &locks, 0) == 1;
    unlock_dirs(&locks);
    free(t.display);
    return ok;
}

static char *encode_text(const char *s, int encoding, DWORD *size)
{
    WCHAR *w;
    int n, i;
    char *buf = NULL;
    BOOL changed = FALSE;
    if (!s || strlen(s) > FILE_LIMIT * 3 || !text_ok(s, 0)) return NULL;
    if (encoding == F_UTF8 || encoding == F_BOM) {
        n = (int)strlen(s) + (encoding == F_BOM ? 3 : 0);
        if (n > FILE_LIMIT) return NULL;
        *size = (DWORD)n;
        return encoding == F_UTF8 ? dupstr(s) : join("\xef\xbb\xbf", s, NULL);
    }
    w = from_utf8(s);
    if (!w) return NULL;
    if (encoding == F_GBK) {
        n = WideCharToMultiByte(936, 0, w, -1, NULL, 0, NULL, NULL);
        if (n > 0 && n <= FILE_LIMIT + 1 && (buf = malloc(n)) != NULL) {
            if (!WideCharToMultiByte(936, 0, w, -1, buf, n, NULL, &changed) || changed) {
                free(buf); buf = NULL;
            } else *size = (DWORD)n - 1;
        }
    } else {
        for (n = 0; w[n]; ++n) {}
        n = n * 2 + 2;
        if (n <= FILE_LIMIT && (buf = malloc(n + 1)) != NULL) {
            memcpy(buf, "\xff\xfe", 2);
            memcpy(buf + 2, w, n - 2);
            if (encoding == F_BE) for (i = 0; i < n; i += 2) {
                char tmp = buf[i]; buf[i] = buf[i+1]; buf[i+1] = tmp;
            }
            buf[n] = 0;
            *size = (DWORD)n;
        }
    }
    free(w);
    return buf;
}

/* Callers always provide a trailing zero outside the counted bytes. */
static char *decode_text(const char *buf, DWORD size, int *encoding)
{
    int n, i;
    DWORD count = 0;
    char *s, *round;
    WCHAR *w;
    if (size >= 2 && (!memcmp(buf, "\xff\xfe", 2) || !memcmp(buf, "\xfe\xff", 2))) {
        if (size & 1) return NULL;
        *encoding = (unsigned char)buf[0] == 0xff ? F_LE : F_BE;
        w = malloc(size);
        if (!w) return NULL;
        for (i = 2; i < (int)size; i += 2) {
            int low = *encoding == F_LE ? i : i + 1;
            w[i/2 - 1] = (WCHAR)((unsigned char)buf[low] | ((unsigned char)buf[low ^ 1] << 8));
        }
        w[size/2 - 1] = 0;
    } else {
        if (strlen(buf) != size) return NULL;
        if (size >= 3 && !memcmp(buf, "\xef\xbb\xbf", 3)) {
            *encoding = F_BOM;
            return text_ok(buf + 3, 0) ? dupstr(buf + 3) : NULL;
        }
        if (!size || utf8_valid(buf, (int)size)) {
            *encoding = F_UTF8;
            return text_ok(buf, 0) ? dupstr(buf) : NULL;
        }
        *encoding = F_GBK;
        n = MultiByteToWideChar(936, 0, buf, -1, NULL, 0);
        if (!n || !(w = malloc(n * sizeof(WCHAR)))) return NULL;
        if (!MultiByteToWideChar(936, 0, buf, -1, w, n)) { free(w); return NULL; }
    }
    s = wide_utf8(w);
    free(w);
    round = encode_text(s, *encoding, &count);
    if (!round || count != size || memcmp(round, buf, size)) { free(s); s = NULL; }
    free(round);
    return s;
}

static void release_snapshot(Snapshot *s)
{
    free(s->bytes);
    free(s->text);
}

/* A missing file is distinct from unreadable or unsafe data. When rechecking
   an overwrite, hold the original read handle until ReplaceFile finishes. */
static int read_bytes(Target *t, Snapshot *s, HANDLE *held, DWORD limit)
{
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE file;
    DWORD n, err;
    int nt = !legacy(), ok = 0;
    file = CreateFile(t->full, GENERIC_READ,
        FILE_SHARE_READ | (held && nt ? FILE_SHARE_DELETE : 0),
        NULL, OPEN_EXISTING, nt ? FILE_FLAG_OPEN_REPARSE_POINT : FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND ? 2 : 0;
    }
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) ||
        info.nNumberOfLinks > 1 || info.nFileSizeHigh || info.nFileSizeLow > limit) goto done;
    s->size = info.nFileSizeLow;
    s->bytes = malloc(s->size + 1);
    if (!s->bytes || !ReadFile(file, s->bytes, s->size, &n, NULL) || n != s->size) goto done;
    s->bytes[n] = 0;
    ok = 1;
done:
    if (held && ok && nt) *held = file;
    else CloseHandle(file);
    return ok;
}

static int snapshot(Target *t, Snapshot *s)
{
    Locks locks = {0};
    int rc = lock_dirs(t, &locks, 0);
    if (rc == 1) rc = read_bytes(t, s, NULL, FILE_LIMIT);
    unlock_dirs(&locks);
    if (rc == 1) {
        s->text = decode_text(s->bytes, s->size, &s->encoding);
        if (!s->text) return 0;
    }
    return rc;
}

#define READ_ERROR L10N("读取失败。请确认文件是工作目录中的普通文本，大小不超过 24 KiB，且编码有效。", \
    "Cannot read file. Check the path, text encoding and 24 KiB size limit.")

int read_local(Job *j, const char *path, TCHAR *full, char **text)
{
    Target t = {0};
    Snapshot s = {0};
    int rc = 0;
    full[0] = 0;
    if (cancelled(j)) rc = -1;
    else if (resolve(j->root, path, 0, &t) && t.inside && snapshot(&t, &s) == 1) {
        lstrcpy(full, t.full);
        rc = 1;
    }
    *text = rc == 1 ? s.text : dupstr(rc < 0 ? L10N("已取消。", "Cancelled.") : READ_ERROR);
    free(s.bytes); free(t.display);
    return rc;
}

static char *list_dir(Target *t)
{
    Locks locks = {0};
    TCHAR pattern[MAX_PATH];
    WIN32_FIND_DATA data;
    HANDLE h = INVALID_HANDLE_VALUE;
    char *result = NULL, *name;
    int len = 0, count = 0, n;
    if (lstrlen(t->full) > MAX_PATH - 3 || lock_dirs(t, &locks, 0) != 1) goto done;
    lstrcpy(pattern, t->full);
    lstrcat(pattern, lstrlen(pattern) == 3 ? TEXT("*") : TEXT("\\*"));
    h = FindFirstFile(pattern, &data);
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) result = dupstr(L10N("（空目录）", "(Empty folder)"));
        goto done;
    }
    result = malloc(LIST_LIMIT + 64);
    if (!result) goto done;
    *result = 0;
    do {
        if (!lstrcmp(data.cFileName, TEXT(".")) || !lstrcmp(data.cFileName, TEXT(".."))) continue;
        if (++count > 100) goto truncated;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        name = to_utf8(data.cFileName);
        if (!name || !text_ok(name, 1)) { free(name); continue; }
        n = (int)strlen(name);
        if (len + n + 3 > LIST_LIMIT) { free(name); goto truncated; }
        memcpy(result + len, name, n);
        free(name);
        len += n;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) result[len++] = '/';
        result[len++] = '\r'; result[len++] = '\n'; result[len] = 0;
    } while (FindNextFile(h, &data));
    if (GetLastError() != ERROR_NO_MORE_FILES) { free(result); result = NULL; }
    else if (!len) strcpy(result, L10N("（没有可列出的项目）", "(No items to show)"));
    goto done;
truncated:
    strcpy(result + len, L10N("（列表过长，已截断）", "(List truncated)"));
done:
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    unlock_dirs(&locks);
    return result;
}

/* Windows 98 has no atomic replace API. Keep a same-directory backup until
   both renames succeed. A failed rollback leaves that backup intact. */
static int replace_existing(Target *t, TCHAR *temp, char **out)
{
#ifdef UNICODE
    (void)out;
    return ReplaceFileW(t->full, temp, NULL, 0, NULL, NULL) != 0;
#else
    TCHAR backup[MAX_PATH];
    if (!legacy()) {
        typedef BOOL (WINAPI *ReplaceFn)(LPCSTR, LPCSTR, LPCSTR, DWORD, LPVOID, LPVOID);
        union { FARPROC proc; ReplaceFn call; } fn;
        fn.proc = GetProcAddress(GetModuleHandleA("kernel32.dll"), "ReplaceFileA");
        return fn.proc && fn.call(t->full, temp, NULL, 0, NULL, NULL);
    }
    if (lstrlen(temp) > MAX_PATH - 5 || (GetFileAttributes(t->full) & FILE_ATTRIBUTE_READONLY)) return 0;
    lstrcpy(backup, temp);
    lstrcat(backup, ".bak");
    if (!MoveFile(t->full, backup)) return 0;
    if (!MoveFile(temp, t->full)) {
        if (!MoveFile(backup, t->full)) {
            char *saved = to_utf8(backup);
            if (saved) *out = join(L10N("写入失败，原文保留在备份文件 ",
                "Write failed. The original file is saved at "), saved, NULL);
            free(saved);
        }
        return 0;
    }
    if (!DeleteFile(backup)) *out = dupstr(L10N("写入完成，同目录保留了 .bak 备份。",
        "File saved. A .bak copy remains in the same folder."));
    return 1;
#endif
}

static int commit(Job *j, Target *t, Snapshot *old, const char *data, DWORD size, char **out)
{
    Locks locks = {0};
    Snapshot now = {0};
    TCHAR temp[MAX_PATH];
    HANDLE h = INVALID_HANDLE_VALUE, held = INVALID_HANDLE_VALUE;
    DWORD n;
    UINT id = (GetTickCount() & 0x7fffu) + 1;
    int ok = 0, created = 0, i;
    if (lstrlen(t->parent) > MAX_PATH - 15 || lock_dirs(t, &locks, !old->bytes) != 1) goto done;
    for (i = 0; i < 64; ++i) {
        if (!GetTempFileName(t->parent, TEXT("aoa"), id++, temp)) goto done;
        if (!lstrcmpi(temp, t->full)) continue;
        h = CreateFile(temp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) goto done;
    }
    if (h == INVALID_HANDLE_VALUE) goto done;
    created = 1;
    if (!WriteFile(h, data, size, &n, NULL) || n != size || !FlushFileBuffers(h)) goto done;
    CloseHandle(h); h = INVALID_HANDLE_VALUE;
    if (cancelled(j)) { ok = -1; goto done; }
    if (!old->bytes) ok = MoveFile(temp, t->full) != 0;
    else {
        if (read_bytes(t, &now, &held, FILE_LIMIT) != 1 || now.size != old->size ||
            memcmp(now.bytes, old->bytes, now.size)) {
            *out = dupstr(L10N("原文件已变更，已停止覆盖。请重新读取。",
                "File changed. Read it again before saving."));
            goto done;
        }
        ok = replace_existing(t, temp, out);
    }
    if (ok == 1) created = 0;
done:
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
    if (created) DeleteFile(temp);
    release_snapshot(&now);
    unlock_dirs(&locks);
    return ok;
}

#ifdef SEED_C
/* Reserve no names during preview. commit() uses a no-replace rename, even
   if another program creates this name while the approval dialog is open. */
char *next_program(Job *j, const char *source)
{
    char *name=dupstr(source), *suffix, *answer=NULL;
    int i;
    if(!name) return NULL;
    suffix=strrchr(name,'.');
    if(!suffix || suffix==name || suffix[-1]=='\\' || suffix[-1]=='/') { free(name); return NULL; }
    *suffix=0;
    for(i=1;i<=99;i++){
        Target t={0};
        Locks locks={0};
        char ending[16];
        int ok;
        if(i==1) strcpy(ending,".exe"); else wsprintfA(ending,"-%u.exe",i);
        answer=join(name,ending,NULL);
        ok=answer && resolve(j->root,answer,0,&t) && t.inside && lock_dirs(&t,&locks,0)==1;
        if(ok && GetFileAttributes(t.full)==INVALID_FILE_ATTRIBUTES)
            ok=GetLastError()==ERROR_FILE_NOT_FOUND ? 2 : 0;
        unlock_dirs(&locks);
        free(t.display);
        if(ok==2) break;
        free(answer); answer=NULL;
        if(!ok) break;
    }
    free(name);
    return answer;
}

int save_program(Job *j, const char *path, const char *data, DWORD size)
{
    Target t={0};
    Snapshot empty={0};
    int result=0;
    char *error=NULL;
    if(resolve(j->root,path,0,&t) && t.inside)
        result=commit(j,&t,&empty,data,size,&error);
    free(t.display); free(error);
    return result;
}
#endif

static int save(Job *j, Target *t, Snapshot *old, const char *content, const char *encoding,
                const char *oldtext, int ask, char **out)
{
    char *edited = NULL, *bytes = NULL, *check = NULL, *preview = NULL;
    const char *match, *error = L10N("文本超过 24 KiB、含控制字符或无法无损转换，请检查编码。",
        "Text exceeds 24 KiB, contains control characters or cannot be encoded without loss.");
    DWORD size = 0;
    int rc = 0, prior = old->bytes ? old->encoding : F_BOM, format = prior, detected;
    if (!content || strlen(content) > FILE_LIMIT * 3) goto done;
    if (oldtext) {
        size_t prefix;
        if (!old->text || !*oldtext || !(match = strstr(old->text, oldtext)) || strstr(match + 1, oldtext)) {
            error = L10N("请提供在原文件中恰好出现一次的非空原文，注意空格和换行符。",
                "Match exactly one passage, including spaces and line breaks.");
            goto done;
        }
        prefix = match - old->text;
        edited = malloc(strlen(old->text) + strlen(content) + 1);
        if (!edited) goto done;
        memcpy(edited, old->text, prefix);
        strcpy(edited + prefix, content);
        strcat(edited, match + strlen(oldtext));
        content = edited;
    } else if (encoding && *encoding && strcmp(encoding, "auto")) {
        if (!strcmp(encoding, "utf8")) format = F_UTF8;
        else if (!strcmp(encoding, "utf8bom")) format = F_BOM;
        else if (!strcmp(encoding, "gbk")) format = F_GBK;
        else { error = L10N("编码可选 auto、utf8、utf8bom 或 gbk。",
            "Use auto, utf8, utf8bom or gbk."); goto done; }
    }
    bytes = encode_text(content, format, &size);
    if (!bytes) goto done;
    check = decode_text(bytes, size, &detected);
    if (!check || strcmp(content, check)) goto done;
    if (ask) {
        preview = join(t->display, "\r\n", old->text ? L10N("", "Original - ") : "",
            old->text ? labels[prior] : L10N("新建文件", "New file"),
            "\r\n", old->text ? old->text : "", L10N("\r\n\r\n写入后 · ", "\r\n\r\nAfter saving - "),
            labels[format], "\r\n", content, NULL);
        if (!preview) goto done;
        if (confirm(j, oldtext ? L10N("替换文字", "Replace text") : L10N("写入文件", "Write file"),
            preview) != 1) { rc = -1; goto done; }
    }
    if (cancelled(j)) { rc = -1; goto done; }
    error = L10N("无法安全写入文件，请核对目录、权限和文件状态。",
        "Cannot save safely. Check the folder, permissions and file status.");
    rc = commit(j, t, old, bytes, size, out);
    if (rc == 1 && !*out) *out = join(L10N("已写入文件（", "File saved ("),
        labels[format], L10N("）。", ")."), NULL);
done:
    if (!rc && !*out) *out = dupstr(error);
    free(edited); free(bytes); free(check); free(preview);
    return rc;
}

/* Use the same per-user directory as the chat store, without creating it
   while reading or presenting a change for approval. */
static int instructions_target(Target *t)
{
    TCHAR base[MAX_PATH];
    DWORD n = GetEnvironmentVariable(TEXT("APPDATA"), base, MAX_PATH);
    if (!n) {
        LPITEMIDLIST pidl = NULL;
        int ok;
        if (FAILED(SHGetSpecialFolderLocation(NULL, CSIDL_APPDATA, &pidl)) || !pidl) return 0;
        ok = SHGetPathFromIDList(pidl, base);
        CoTaskMemFree(pidl);
        if (!ok) return 0;
        n = lstrlen(base);
    }
    if (n < 3 || n >= MAX_PATH) return 0;
    while (n > 3 && *CharPrev(base, base + n) == TEXT('\\')) base[--n] = 0;
    return valid_root(base) &&
           resolve(base, "AlwaysOnAI/AGENT.md", 0, t) && t->inside;
}

static int same_dir(const TCHAR *a, const TCHAR *b)
{
    TCHAR x[MAX_PATH], y[MAX_PATH];
    DWORD nx, ny;
    if (!lstrcmpi(a, b)) return 1;
    if (!valid_root(a) || !valid_root(b)) return 0;
    nx = GetShortPathName(a, x, MAX_PATH);
    ny = GetShortPathName(b, y, MAX_PATH);
    return nx && nx < MAX_PATH && ny && ny < MAX_PATH && !lstrcmpi(x, y);
}

static int global_target(Target *t)
{
    Target global = {0};
    TCHAR parent[MAX_PATH], *end, *p;
    const char *name = strrchr(t->display, '\\');
    int blocked = 0;
    if (!name || lstrcmpiA(name + 1, "AGENT.md")) return 0;
    if (instructions_target(&global)) {
        blocked = same_dir(t->parent, global.parent);
        /* A first write might use short names for APPDATA before the
           AlwaysOnAI child directory exists. Compare its parent too. */
        if (!blocked) {
            lstrcpy(parent, t->parent);
            end = parent + 2;
            for (p = parent + 3; *p; p = CharNext(p)) if (*p == TEXT('\\')) end = p;
            if (!lstrcmpi(end + 1, TEXT("AlwaysOnAI"))) {
                end[end == parent + 2 ? 1 : 0] = 0;
                global.parent[global.base] = 0;
                blocked = same_dir(parent, global.parent);
            }
        }
    }
    free(global.display);
    return blocked;
}

/* Private storage for instructions.c. Read returns 2 for a missing file.
   Write checks the exact approved bytes again, including any UTF-8 BOM. */
int instructions_io(Job *j, const char *old, const char *next, char **out)
{
    Target t = {0};
    Locks locks = {0};
    Snapshot s = {0};
    int rc = 0, state;
    *out = NULL;
    if (!instructions_target(&t)) goto done;
    state = lock_dirs(&t, &locks, 0);
    if (state == 1) state = read_bytes(&t, &s, NULL, 8192);
    unlock_dirs(&locks);
    if (!state || (state == 1 && (strlen(s.bytes) != s.size || !text_ok(s.bytes, 0)))) goto done;
    if (!next) {
        *out = s.bytes; s.bytes = NULL; rc = state;
    } else if (j && strlen(next) <= 8192 && text_ok(next, 0) &&
               (old ? (state == 1 && !strcmp(s.bytes, old)) : state == 2)) {
        rc = commit(j, &t, &s, next, (DWORD)strlen(next), out);
    }
done:
    release_snapshot(&s); free(t.display);
    return rc;
}

static const char *format_of(const char *path)
{
    const char *p=strrchr(path,'.');
    if(!p) return NULL;
    if(!lstrcmpiA(p,".docx")) return "docx";
    if(!lstrcmpiA(p,".xlsx")) return "xlsx";
    if(!lstrcmpiA(p,".pptx")) return "pptx";
    return NULL;
}

static int html_file(const char *path)
{
    const char *p=strrchr(path,'.');
    return p && (!lstrcmpiA(p,".html") || !lstrcmpiA(p,".htm"));
}

static char *extract_document(Target *t, const char *format)
{
    Snapshot doc={0};
    Locks locks={0};
    char *text=NULL;
    if(lock_dirs(t,&locks,0)==1 && read_bytes(t,&doc,NULL,4u*1024*1024)==1)
        text=office_read(format,doc.bytes,doc.size);
    unlock_dirs(&locks);
    release_snapshot(&doc);
    return text;
}

/* Manual local preview never calls a model, starts a viewer or adds a chat. */
char *local_preview(const TCHAR *full,int *kind)
{
    TCHAR drive[4];
    Target t={0};
    Snapshot doc={0};
    const char *format,*ext;
    char *name=to_utf8(full),*text=NULL;
    *kind=0;
    if(!name || !absolute(name)) goto done;
    lstrcpyn(drive,full,4);
    if(!resolve(drive,name,0,&t)) goto done;
    format=format_of(name);
    ext=strrchr(name,'.');
    if(format) {
        *kind=!strcmp(format,"xlsx")?1:!strcmp(format,"pptx")?2:0;
        text=extract_document(&t,format);
    } else if(snapshot(&t,&doc)==1) {
        if(html_file(name)) text=web_preview(doc.text);
        else {
            if(ext && !lstrcmpiA(ext,".tsv")) *kind=1;
            text=doc.text; doc.text=NULL;
        }
    }
done:
    free(name); free(t.display); release_snapshot(&doc);
    return text;
}

char *local_source(const TCHAR *full)
{
    TCHAR drive[4];
    Target t={0};
    Snapshot s={0};
    char *name=to_utf8(full),*text=NULL;
    if(name && absolute(name)) {
        lstrcpyn(drive,full,4);
        if(resolve(drive,name,0,&t) && snapshot(&t,&s)==1) { text=s.text; s.text=NULL; }
    }
    free(name);free(t.display);release_snapshot(&s);
    return text;
}

int save_preview_copy(const TCHAR *full,const char *content,int kind)
{
    static const char *types[]={NULL,"xlsx","pptx","docx"};
    static const char *extensions[]={".txt",".md",".htm",".html",".c",".h",".css",".js",".vbs",
        ".tsv",".csv",".json",".xml",".ini",".log",".bat",".cmd",".py",".sql",".svg",NULL};
    TCHAR drive[4];
    Job local={0};
    Target t={0};
    Snapshot empty={0};
    char *name=to_utf8(full),*error=NULL;
    const char *format,*ext,*data=content;
    void *packed=NULL;
    size_t bytes;
    int i,ok=0;
    if(!name || !absolute(name) || !content || kind<0 || kind>3 ||
       strlen(content)>FILE_LIMIT || !text_ok(content,0)) goto done;
    lstrcpyn(drive,full,4);
    if(!resolve(drive,name,0,&t) || global_target(&t) ||
       GetFileAttributes(t.full)!=INVALID_FILE_ATTRIBUTES || GetLastError()!=ERROR_FILE_NOT_FOUND) goto done;
    if(kind){
        format=format_of(name);
        if(!format || strcmp(format,types[kind]) || !office_create(format,content,&packed,&bytes)) goto done;
        data=packed;
    } else {
        ext=strrchr(name,'.');
        if(!ext) goto done;
        for(i=0;extensions[i] && lstrcmpiA(ext,extensions[i]);++i) {}
        if(!extensions[i]) goto done;
        bytes=strlen(content);
    }
    ok=commit(&local,&t,&empty,data,(DWORD)bytes,&error)==1;
done:
    free(error);free(t.display);free(name);free(packed);
    return ok;
}

int document_tool(Job *j,const char *name,const char *path,const char *content,char **out)
{
    int create=!strcmp(name,"create_office"),web=!strcmp(name,"check_html"),rc=0;
    const char *format=path?format_of(path):NULL;
    const char *error=L10N("请使用工作区内的 .docx、.xlsx、.pptx 或网页文件。",
                            "Choose a workspace .docx, .xlsx, .pptx or HTML file.");
    Target t={0};
    Snapshot doc={0};
    void *data=NULL;
    size_t size=0;
    char *preview=NULL;
    *out=NULL;
    if(cancelled(j)) {rc=-1; goto done;}
    if(!path || (web?!html_file(path):!format) || !resolve(j->root,path,0,&t) || !t.inside) goto done;
    if(create && (!content || !*content || strlen(content)>FILE_LIMIT || !text_ok(content,0))) {
        error=L10N("文档内容为空、超过 24 KiB 或含控制字符。","Empty, unsafe or oversized content (limit 24 KiB).");
        goto done;
    }
    if(!j->mode) {
        preview=join(t.display,"\r\n\r\n",create?content:web?
            L10N("只检查网页结构，诊断返回模型。","Check markup and send diagnostics to the model."):
            L10N("提取文档正文并发送给模型。","Extract document text and send it to the model."),NULL);
        if(!preview || confirm(j,create?L10N("新建办公文件","Create document"):
           web?L10N("检查网页","Check HTML"):L10N("读取办公文件","Read document"),preview)!=1 || cancelled(j)) {
            rc=-1; goto done;
        }
    }
    if(create) {
        error=L10N("无法生成文件。检查行列数、幻灯片页数及分隔符。","Check row, column, slide and separator limits.");
        if(!office_create(format,content,&data,&size)) goto done;
        error=L10N("新建失败。已有文件不会覆盖，请换一个文件名。","Cannot create file. Existing files are preserved. Choose another name.");
        rc=commit(j,&t,&doc,data,(DWORD)size,out);
        if(rc==1) *out=join(L10N("已创建 ","Created "),path,NULL);
    } else if(web) {
        error=READ_ERROR;
        if(snapshot(&t,&doc)==1) *out=web_check(doc.text);
        rc=*out!=NULL;
    } else {
        error=L10N("读取失败。仅支持小型未加密 Office 文档，文件上限 4 MiB，提取文本上限 24 KiB。",
                   "Cannot read document. Use a small unencrypted Office file up to 4 MiB with up to 24 KiB of text.");
        *out=extract_document(&t,format);
        rc=*out!=NULL;
    }
done:
    if(!*out) *out=dupstr(rc<0?L10N("已取消。","Canceled."):error);
    release_snapshot(&doc);
    free(data);free(preview);free(t.display);
    return rc;
}

int file_tool(Job *j, const char *name, const char *path, const char *content,
              const char *encoding, const char *oldtext, char **out)
{
    Target t = {0};
    Snapshot old = {0};
    int rc = 0, state, ask, list, edit, write;
    const char *error = L10N("请指定本地磁盘的有效路径，不允许设备名、网络路径或上级跳转。",
        "Use a local path without device names, network shares or '..'.");
    char *preview = NULL;
    *out = NULL;
    if (cancelled(j)) { rc = -1; goto done; }
    if (!name) goto done;
    list = !strcmp(name, "list_files");
    edit = !strcmp(name, "edit_file");
    write = edit || !strcmp(name, "write_file");
    if (!list && !write && strcmp(name, "read_file")) goto done;
    if (write && (!content || (edit && (!oldtext || !*oldtext)))) {
        error = L10N("缺少文本或待替换的非空原文。", "Missing content or text to replace."); goto done;
    }
    if (!resolve(j->root, path, list, &t)) goto done;
    if (write && global_target(&t)) {
        error = L10N("全局 AGENT.md 只能通过 write_instructions 提交审批。",
                     "Use write_instructions for approval to change the global AGENT.md.");
        goto done;
    }
    ask = j->mode != 2 && !(j->mode == 1 && t.inside);
    if (ask) {
        preview = join(t.inside ? "" : L10N("工作区外\r\n", "Outside the workspace\r\n"), t.display, "\r\n",
            write ? L10N("先读取原文件生成预览，写入前会再次确认。",
                "Read the original file for a preview. You will be asked again before saving.") :
            (list ? L10N("目录内的名称将发送给模型。", "Send the names in this folder to the model.") :
                    L10N("文件全文将发送给模型。", "Send the entire file to the model.")), NULL);
        if (!preview) goto done;
        if (confirm(j, write ? L10N("准备写入预览", "Prepare preview") :
            (list ? L10N("列出目录", "List folder") : L10N("读取文件", "Read file")), preview) != 1 ||
            cancelled(j)) { rc = -1; goto done; }
    }
    if (list) {
        *out = list_dir(&t);
        rc = *out != NULL;
        error = L10N("无法列出目录，请核对路径和权限。", "Cannot list folder. Check path and permissions.");
        goto done;
    }
    state = snapshot(&t, &old);
    if (!state || (state == 2 && (!write || edit))) {
        error = state == 2 ? L10N("文件不存在。", "File not found.") : READ_ERROR;
        goto done;
    }
    if (write) rc = save(j, &t, &old, content, encoding, edit ? oldtext : NULL, ask, out);
    else { *out = old.text; old.text = NULL; rc = 1; }
done:
    if (!*out) *out = dupstr(rc < 0 ? L10N("未获批准或已取消。", "Declined or cancelled.") : error);
    free(t.display); free(preview); release_snapshot(&old);
    return rc;
}
