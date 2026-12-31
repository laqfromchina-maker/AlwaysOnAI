#include "seed.h"
#include "yyjson.h"

/* The only variable part of a file name is an eight-digit hex identifier. */
static int hex_digit(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int chat_path(TCHAR *path, const TCHAR *folder, const char *id)
{
    int i, n = lstrlen(folder);
    if (!id || n > MAX_PATH - 13) return 0;
    lstrcpy(path, folder);
    for (i = 0; i < 8; ++i) {
        if (!hex_digit(id[i])) return 0;
        path[n+i] = (TCHAR)id[i];
    }
    if (id[8]) return 0;
    lstrcpy(path + n + 8, TEXT(".aic"));
    return 1;
}

/* Check the open handle before reading or changing any bytes. */
static HANDLE open_chat(const TCHAR *path, int write, int create)
{
    BY_HANDLE_FILE_INFORMATION info;
    DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE f;
#ifndef UNICODE
#pragma warning(suppress:4996)
    if (GetVersion() & 0x80000000u) flags = FILE_ATTRIBUTE_NORMAL;
#endif
    f = CreateFile(path, GENERIC_READ | (write ? GENERIC_WRITE : 0),
                   write ? 0 : FILE_SHARE_READ, NULL, create ? CREATE_NEW : OPEN_EXISTING, flags, NULL);
    if (f == INVALID_HANDLE_VALUE) return f;
    if (GetFileType(f) != FILE_TYPE_DISK || !GetFileInformationByHandle(f, &info) ||
        info.nNumberOfLinks > 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) {
        CloseHandle(f);
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    return f;
}

/* Keep all sidecars and staging files 8.3-compatible. A new ID remains
   invisible to enumeration until its complete .aip is renamed to .aic. */
static void sibling(TCHAR *dst, const TCHAR *path, TCHAR suffix)
{
    lstrcpy(dst, path);
    dst[lstrlen(dst)-1] = suffix;
}

static int absent(const TCHAR *path)
{
    return GetFileAttributes(path) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND;
}

static HANDLE fresh_chat(const TCHAR *folder, TCHAR *path, char id[9])
{
    DWORD seed = GetTickCount() ^ (GetCurrentProcessId() << 16);
    TCHAR check[MAX_PATH];
    HANDLE f;
    int i, k;
    for (i = 0; i < 1024; ++i, ++seed) {
        for (k = 0; k < 8; ++k) id[7-k] = "0123456789ABCDEF"[(seed >> (4*k)) & 15];
        id[8] = 0;
        if (!chat_path(path, folder, id)) break;
        if (!absent(path)) continue;
        sibling(check, path, TEXT('m'));
        if (!absent(check)) continue;
        path[lstrlen(path)-1] = TEXT('p');
        f = open_chat(path, 1, 1);
        if (f != INVALID_HANDLE_VALUE) return f;
        if (GetLastError() != ERROR_FILE_EXISTS) break;
    }
    return INVALID_HANDLE_VALUE;
}

static int publish_chat(const TCHAR *pending)
{
    TCHAR path[MAX_PATH];
    sibling(path, pending, TEXT('c'));
    return MoveFile(pending, path) != 0;
}

static int append_line(HANDLE f, char *line, DWORD length)
{
    LONG hi = 0;
    DWORD low, n;
    char last;
    SetLastError(NO_ERROR);
    low = SetFilePointer(f, 0, &hi, FILE_END);
    if (low == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR) return 0;
    /* Never append to a torn record after a power loss. */
    if (low || hi) {
        LONG back = -1;
        SetLastError(NO_ERROR);
        if ((SetFilePointer(f, -1, &back, FILE_END) == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR) ||
            !ReadFile(f, &last, 1, &n, NULL) || n != 1 || last != '\n') return 0;
    }
    line[length++] = '\n'; /* reuse the sealed record's trailing NUL */
    if (WriteFile(f, line, length, &n, NULL) && n == length && FlushFileBuffers(f)) return 1;
    SetLastError(NO_ERROR);
    if (SetFilePointer(f, (LONG)low, &hi, FILE_BEGIN) != INVALID_SET_FILE_POINTER || GetLastError() == NO_ERROR)
        SetEndOfFile(f);
    return 0;
}

/* The live store always receives sealed records. Legacy plaintext is
   accepted only by the importer, never as a fallback for a failed unseal. */
static int sealed(const char *s, size_t n)
{
    return s && n > 3 && n <= 2u * NET_LIMIT && (s[0] == 'A' || s[0] == 'B') &&
           s[1] == '1' && s[2] == '.';
}

static char *seal_turn(const char *question, const char *reply, size_t *length)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *obj;
    char *line = NULL, *record = NULL;
    size_t size = 0;
    if (!doc) return NULL;
    obj = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, obj);
    if (obj && yyjson_mut_obj_add_str(doc, obj, "q", question) &&
        yyjson_mut_obj_add_str(doc, obj, "a", reply)) line = yyjson_mut_write(doc, 0, &size);
    yyjson_mut_doc_free(doc);
    if (line && size <= NET_LIMIT) record = seal_record(line, size, length);
    free(line);
    if (!record || !sealed(record, *length)) { free(record); return NULL; }
    return record;
}

/* A reader holds only one question/reply and a small input block. The
   comparison used during restore does not collect whole chats in memory. */
typedef struct {
    HANDLE f;
    char block[1024], *line, *plain;
    DWORD pos, count;
    size_t cap;
    yyjson_doc *doc;
    const char *q, *a;
    char format;
} Reader;

static void release_turn(Reader *r)
{
    if (r->doc) yyjson_doc_free(r->doc);
    free(r->plain);
    r->doc = NULL;
    r->plain = NULL;
}

static void release_reader(Reader *r)
{
    release_turn(r);
    free(r->line);
}

/* Explicit migration can also read old JSONL. Other operations require
   the expected envelope, including during verification of a new backup. */
enum { LIVE_CHAT = 0, OLD_CHAT, BACKUP_CHAT };

/* 1 = complete, validated turn, 0 = clean EOF, -1 = damaged or inaccessible. */
static int next_turn(Reader *r, int source)
{
    size_t used = 0, size;
    char *text;
    yyjson_val *obj, *q, *a;
    release_turn(r);
    for (;;) {
        char *p, *lf;
        size_t n;
        if (r->pos == r->count) {
            if (!ReadFile(r->f, r->block, sizeof(r->block), &r->count, NULL)) return -1;
            if (!r->count) return used ? -1 : 0;
            r->pos = 0;
        }
        p = r->block + r->pos;
        lf = memchr(p, '\n', r->count-r->pos);
        n = lf ? (size_t)(lf-p) : r->count-r->pos;
        if (used+n > 2u*NET_LIMIT) return -1;
        if (used+n > r->cap) {
            char *grown;
            if (!r->cap) r->cap = sizeof(r->block);
            while (r->cap < used+n) r->cap *= 2;
            grown = realloc(r->line, r->cap + YYJSON_PADDING_SIZE);
            if (!grown) return -1;
            r->line = grown;
        }
        if (n) memcpy(r->line+used, p, n);
        used += n;
        r->pos += (DWORD)n;
        if (lf) { ++r->pos; break; }
    }
    if (used && r->line[used-1] == '\r') --used;
    if (!used) return -1;
    memset(r->line + used, 0, YYJSON_PADDING_SIZE);
    if (sealed(r->line, used)) {
        if (r->line[0] != (source == BACKUP_CHAT ? 'B' : 'A')) return -1;
        if (r->format && r->format != r->line[0]) return -1;
        r->format = r->line[0];
        r->plain = unseal_record(r->line, used, &size);
        text = r->plain;
    } else if (source == OLD_CHAT) {
        if (r->format && r->format != 'J') return -1;
        r->format = 'J';
        text = r->line;
        size = used;
    } else return -1;
    if (!text || !size || size > NET_LIMIT) return -1;
    r->doc = yyjson_read_opts(text, size, YYJSON_READ_INSITU, NULL, NULL);
    if (!r->doc) return -1;
    obj = yyjson_doc_get_root(r->doc);
    q = yyjson_obj_get(obj, "q"); a = yyjson_obj_get(obj, "a");
    if (yyjson_obj_size(obj) != 2 || !yyjson_is_str(q) || !yyjson_is_str(a) ||
        !yyjson_get_len(q) || !yyjson_get_len(a)) return -1;
    r->q = yyjson_get_str(q);
    r->a = yyjson_get_str(a);
    return strlen(r->q) == yyjson_get_len(q) && strlen(r->a) == yyjson_get_len(a) ? 1 : -1;
}

static int stream_chat(HANDLE f, ChatVisitor visit, void *data, unsigned turns, HANDLE copy, int source)
{
    Reader r = {0};
    int any = 0, ok = 0, status;
    r.f = f;
    while ((status = next_turn(&r, source)) == 1) {
        if (copy) {
            size_t n = 0;
            DWORD wrote;
            char *record = seal_turn(r.q, r.a, &n);
            if (!record) break;
            record[n++] = '\n';
            status = WriteFile(copy, record, (DWORD)n, &wrote, NULL) && wrote == n;
            free(record);
            if (!status) { status = -1; break; }
        }
        if (visit) visit(r.q, r.a, data);
        any = 1;
        if (turns && !--turns) { ok = 1; break; }
    }
    if (!status && !turns && any) ok = 1;
    release_reader(&r);
    return ok;
}

int chat_save(char id[9], const char *question, const char *reply)
{
    TCHAR folder[MAX_PATH], path[MAX_PATH];
    char fresh[9] = {0}, *line;
    HANDLE f = INVALID_HANDLE_VALUE;
    size_t length = 0;
    int ok = 0;
    if (!id || !question || !*question || !reply || !*reply ||
        strlen(question) > NET_LIMIT || strlen(reply) > NET_LIMIT || !chat_storage(folder)) return 0;
    line = seal_turn(question, reply, &length);
    if (!line) return 0;
    if (!*id) f = fresh_chat(folder, path, fresh);
    else if (chat_path(path, folder, id)) f = open_chat(path, 1, 0);
    if (f != INVALID_HANDLE_VALUE) {
        if (!*id || stream_chat(f, NULL, NULL, 1, NULL, 0))
            ok = append_line(f, line, (DWORD)length);
        CloseHandle(f);
        if (!*id) {
            if (ok) ok = publish_chat(path);
            if (ok) memcpy(id, fresh, sizeof(fresh));
            else DeleteFile(path);
        }
    }
    free(line);
    return ok;
}

int chat_load(const char *id, ChatVisitor visit, void *data)
{
    TCHAR folder[MAX_PATH], path[MAX_PATH];
    HANDLE f;
    int ok;
    if (!visit || !chat_storage(folder) || !chat_path(path, folder, id)) return 0;
    f = open_chat(path, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return 0;
    ok = stream_chat(f, visit, data, 0, NULL, 0);
    CloseHandle(f);
    return ok;
}

/* The fixed-size sidecar has no pointer, compiler padding or code-page
   dependent fields. Never copy unused bytes from a caller's edit buffer. */
typedef struct {
    char magic[4];
    unsigned char flags;
    char title[192], group[96];
} ChatMeta;

static int label_ok(const char *s, size_t room)
{
    size_t i;
    for (i = 0; i < room && s[i]; ++i)
        if ((unsigned char)s[i] < 32 || s[i] == 127) return 0;
    return i < room && utf8_valid(s, (int)i);
}

static int read_meta(const TCHAR *path, ChatEntry *e, int source)
{
    TCHAR name[MAX_PATH];
    ChatMeta m;
    HANDLE f;
    DWORD n, hi, bytes;
    size_t size = 0;
    char *raw = NULL, *plain = NULL;
    int ok = 0;
    sibling(name, path, TEXT('m'));
    f = open_chat(name, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bytes = GetFileSize(f, &hi);
    if (bytes && bytes <= 2u * NET_LIMIT && !hi && (raw = malloc(bytes+1)) != NULL &&
        ReadFile(f, raw, bytes, &n, NULL) && n == bytes) {
        raw[bytes] = 0;
        if (sealed(raw, bytes) && raw[0] == (source == BACKUP_CHAT ? 'B' : 'A')) {
            plain = unseal_record(raw, bytes, &size);
            if (plain && size == sizeof(m)) { memcpy(&m, plain, size); ok = 1; }
        } else if (source == OLD_CHAT && bytes == sizeof(m)) {
            memcpy(&m, raw, sizeof(m));
            ok = 1;
        }
    }
    CloseHandle(f);
    free(plain); free(raw);
    if (!ok || memcmp(m.magic, "AIM1", 4) || m.flags > 3 ||
        !label_ok(m.title, sizeof(m.title)) || !label_ok(m.group, sizeof(m.group))) return 0;
    strcpy(e->title, m.title);
    strcpy(e->group, m.group);
    e->pinned = m.flags & 1;
    e->archived = m.flags >> 1;
    return 1;
}

static int metadata(const TCHAR *path, ChatEntry *e) { return read_meta(path, e, 0); }

/* MoveFile with a same-directory rollback name also works on Windows 98.
   A rewind publishes its new transcript as the last step. A failed publish
   restores the old metadata without ever modifying the source transcript. */
static int change_meta(const TCHAR *path, const ChatEntry *e, int fresh, const TCHAR *publish)
{
    TCHAR name[MAX_PATH], temp[MAX_PATH], backup[MAX_PATH];
    ChatMeta m = {0};
    DWORD n;
    HANDLE f;
    size_t size = 0;
    char *record = NULL;
    int staged = 0, backed = 0, ok = 0;
    sibling(name, path, TEXT('m'));
    sibling(temp, path, TEXT('t'));
    sibling(backup, path, TEXT('b'));
    if (e) {
        if (!label_ok(e->title, sizeof(e->title)) || !label_ok(e->group, sizeof(e->group))) return 0;
        memcpy(m.magic, "AIM1", 4);
        m.flags = (unsigned char)(!!e->pinned + 2 * !!e->archived);
        strcpy(m.title, e->title);
        strcpy(m.group, e->group);
        record = seal_record(&m, sizeof(m), &size);
        if (!sealed(record, size)) goto done;
        f = open_chat(temp, 1, 1);
        if (f == INVALID_HANDLE_VALUE) goto done;
        staged = 1;
        ok = WriteFile(f, record, (DWORD)size, &n, NULL) && n == size && FlushFileBuffers(f);
        CloseHandle(f);
        if (!ok) goto done;
        ok = 0;
    }
    if (!fresh && !absent(name)) {
        f = open_chat(name, 1, 0);
        if (f == INVALID_HANDLE_VALUE) goto done;
        CloseHandle(f);
        if (!MoveFile(name, backup)) goto done;
        backed = 1;
    }
    if (!e) ok = DeleteFile(path) != 0;
    else if (MoveFile(temp, name)) {
        staged = 0;
        ok = !publish || publish_chat(publish);
        if (!ok) DeleteFile(name);
    }
    if (backed) {
        if (ok) DeleteFile(backup);
        else MoveFile(backup, name);
    }
done:
    free(record);
    if (staged) DeleteFile(temp);
    return ok;
}

int chat_set(const ChatEntry *e)
{
    TCHAR folder[MAX_PATH], path[MAX_PATH];
    ChatEntry prior = {0};
    HANDLE f;
    int ok;
    if (!e || !chat_storage(folder) || !chat_path(path, folder, e->id)) return 0;
    f = open_chat(path, 1, 0);
    if (f == INVALID_HANDLE_VALUE) return 0;
    ok = metadata(path, &prior) && stream_chat(f, NULL, NULL, 1, NULL, 0) &&
         change_meta(path, e, 0, NULL);
    CloseHandle(f);
    return ok;
}

int chat_delete(const char *id)
{
    TCHAR folder[MAX_PATH], path[MAX_PATH];
    HANDLE f;
    if (!chat_storage(folder) || !chat_path(path, folder, id)) return 0;
    f = open_chat(path, 1, 0);
    if (f == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(f);
    return change_meta(path, NULL, 0, NULL);
}

static void title_of(const char *q, const char *a, void *data)
{
    ChatEntry *entry = data;
    size_t i, len, max = sizeof(entry->title) - 4;
    (void)a;
    if (*entry->title) return;
    len = strlen(q);
    if (len > max) {
        while (((unsigned char)q[max] & 0xc0) == 0x80) --max;
        len = max;
    }
    for (i = 0; i < len; ++i)
        entry->title[i] = (unsigned char)q[i] < 32 || q[i] == 127 ? ' ' : q[i];
    strcpy(entry->title + len, q[len] ? "..." : "");
}

int chat_get(const char *id, ChatEntry *e)
{
    TCHAR folder[MAX_PATH], path[MAX_PATH];
    BY_HANDLE_FILE_INFORMATION info;
    ChatEntry item = {0};
    HANDLE f;
    int ok;
    if (!e || !chat_storage(folder) || !chat_path(path, folder, id)) return 0;
    f = open_chat(path, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return 0;
    ok = GetFileInformationByHandle(f, &info) && metadata(path, &item) &&
        (*item.title || stream_chat(f, title_of, &item, 1, NULL, 0));
    CloseHandle(f);
    if (ok) {
        strcpy(item.id, id);
        item.updated = info.ftLastWriteTime;
        *e = item;
    }
    return ok;
}

int chat_branch(const char *id, unsigned turns, int rewind, char result[9])
{
    TCHAR folder[MAX_PATH], path[MAX_PATH], temp[MAX_PATH], side[MAX_PATH];
    ChatEntry original = {0}, branch;
    HANDLE src, dest;
    char fresh[9];
    int ok = 0;
    if (!result || !turns || (rewind != 0 && rewind != 1) ||
        !chat_storage(folder) || !chat_path(path, folder, id)) return 0;
    src = open_chat(path, rewind, 0);
    if (src == INVALID_HANDLE_VALUE) return 0;
    if (!metadata(path, &original)) goto done;
    dest = fresh_chat(folder, temp, fresh);
    if (dest == INVALID_HANDLE_VALUE) goto done;
    ok = stream_chat(src, title_of, &original, turns, dest, 0) && FlushFileBuffers(dest);
    CloseHandle(dest);
    if (ok) {
        branch = original;
        branch.archived = 0;
        if (!rewind) {
            const char *prefix = L10N("分支 · ", "Branch - ");
            size_t start = strlen(prefix), len = strlen(original.title);
            branch.pinned = 0;
            if (start + len >= sizeof(branch.title)) {
                len = sizeof(branch.title) - 1 - start;
                while (((unsigned char)original.title[len] & 0xc0) == 0x80) --len;
            }
            strcpy(branch.title, prefix);
            memcpy(branch.title + start, original.title, len);
            branch.title[start + len] = 0;
        }
        ok = change_meta(temp, &branch, 1, NULL);
        if (ok) {
            original.archived = 1;
            ok = rewind ? change_meta(path, &original, 0, temp) : publish_chat(temp);
            if (!ok) {
                sibling(side, temp, TEXT('m'));
                DeleteFile(side);
            }
        }
    }
    if (ok) memcpy(result, fresh, 9);
    else DeleteFile(temp);
done:
    CloseHandle(src);
    return ok;
}

static int newer(const ChatEntry *a, const ChatEntry *b)
{
    LONG order = CompareFileTime(&a->updated, &b->updated);
    if (a->pinned != b->pinned) return a->pinned > b->pinned;
    return order ? order > 0 : strcmp(a->id, b->id) > 0;
}

int chats_filter(ChatEntry items[CHAT_PAGE], const ChatEntry *before, int *more,
                 int archived, const char *group)
{
    TCHAR folder[MAX_PATH], path[MAX_PATH];
    WIN32_FIND_DATA fd;
    ChatEntry e = {0}, marker;
    char filter[96];
    HANDLE search, f;
    int i, pos, count = 0;
    DWORD err;
    if (!items || !more || (archived != 0 && archived != 1) || !chat_storage(folder)) return -1;
    if (before) { marker = *before; marker.id[8] = 0; before = &marker; }
    if (group) {
        if (!label_ok(group, sizeof(filter))) return -1;
        strcpy(filter, group);
    }
    *more = 0;
    lstrcpy(path, folder);
    lstrcat(path, TEXT("*.aic"));
    search = FindFirstFile(path, &fd);
    if (search == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : -1;
    do {
        if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            lstrlen(fd.cFileName) != 12 || lstrcmpi(fd.cFileName + 8, TEXT(".aic"))) continue;
        memset(&e, 0, sizeof(e));
        for (i = 0; i < 8 && hex_digit(fd.cFileName[i]); ++i) e.id[i] = (char)fd.cFileName[i];
        if (i != 8) continue;
        e.updated = fd.ftLastWriteTime;
        if (!chat_path(path, folder, e.id)) continue;
        f = open_chat(path, 0, 0);
        if (f == INVALID_HANDLE_VALUE) continue;
        metadata(path, &e);
        CloseHandle(f);
        if (e.archived != archived || (group && strcmp(e.group, filter)) ||
            (before && !newer(before, &e))) continue;
        for (pos = 0; pos < count && !newer(&e, &items[pos]); ++pos) {}
        if (count == CHAT_PAGE) *more = 1;
        else ++count;
        if (pos == CHAT_PAGE) continue;
        memmove(items + pos + 1, items + pos, (count - pos - 1) * sizeof(*items));
        items[pos] = e;
    } while (FindNextFile(search, &fd));
    err = GetLastError();
    FindClose(search);
    if (err != ERROR_NO_MORE_FILES) return -1;
    /* Read only the first line of files actually displayed on this page. */
    for (i = 0; i < count; ++i) {
        if (*items[i].title) continue;
        if (!chat_path(path, folder, items[i].id)) return -1;
        f = open_chat(path, 0, 0);
        if (f == INVALID_HANDLE_VALUE || !stream_chat(f, title_of, items + i, 1, NULL, 0))
            strcpy(items[i].title, L10N("（无法读取的会话）", "(Unreadable chat)"));
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    }
    return count;
}

int chats_list(ChatEntry items[CHAT_PAGE], const ChatEntry *before, int *more)
{
    return chats_filter(items, before, more, 0, NULL);
}

/* Sealing uses a fresh nonce, so compare validated question/reply pairs,
   never ciphertext. A duplicate does not overwrite newer local labels. */
static int same_turns(HANDLE source, HANDLE current, int input, int output)
{
    Reader a = {0}, b = {0};
    int n, any = 0, same = 0;
    a.f = source; b.f = current;
    while ((n = next_turn(&a, input)) >= 0) {
        if (next_turn(&b, output) != n) break;
        if (!n) { same = any; break; }
        if (strcmp(a.q, b.q) || strcmp(a.a, b.a)) break;
        any = 1;
    }
    release_reader(&a);
    release_reader(&b);
    return same;
}

/* Deterministic alternate IDs make repeat restores idempotent even after
   a collision. Vary the high digits first to avoid adjacent tick-based IDs. */
static void alternate(char id[9])
{
    int i;
    for (i = 0; i < 8; ++i) {
        if (id[i] == 'F' || id[i] == 'f') { id[i] = '0'; continue; }
        id[i] = id[i] == '9' ? 'A' : (char)(id[i]+1);
        break;
    }
}

static int import_one(const TCHAR *from, const TCHAR *to, char id[9], int *added, int input, int output)
{
    TCHAR path[MAX_PATH], side[MAX_PATH];
    ChatEntry e = {0};
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE src, dest;
    int i, ok = 0;
    if (!chat_path(path, from, id)) return 0;
    src = open_chat(path, 0, 0);
    if (src == INVALID_HANDLE_VALUE) return 0;
    if (!GetFileInformationByHandle(src, &info) || !read_meta(path, &e, input)) goto done;
    for (i = 0; i < 1024; ++i, alternate(id)) {
        if (!chat_path(path, to, id)) goto done;
        if (!absent(path)) {
            dest = open_chat(path, 0, 0);
            if (dest == INVALID_HANDLE_VALUE) goto done;
            ok = same_turns(src, dest, input, output);
            CloseHandle(dest);
            if (ok || SetFilePointer(src, 0, NULL, FILE_BEGIN) != 0) goto done;
            continue;
        }
        sibling(side, path, TEXT('m'));
        if (!absent(side)) continue;
        path[lstrlen(path)-1] = TEXT('p');
        dest = open_chat(path, 1, 1);
        if (dest == INVALID_HANDLE_VALUE) goto done;
        /* Keep both handles open until the staged ciphertext is checked.
           Retain the source's last activity time for history pagination. */
        ok = stream_chat(src, NULL, NULL, 0, dest, input) && FlushFileBuffers(dest) &&
            SetFilePointer(src, 0, NULL, FILE_BEGIN) == 0 &&
            SetFilePointer(dest, 0, NULL, FILE_BEGIN) == 0 &&
            same_turns(src, dest, input, output) &&
            SetFileTime(dest, NULL, NULL, &info.ftLastWriteTime);
        CloseHandle(dest);
        if (ok) {
            if (*e.title || *e.group || e.pinned || e.archived)
                ok = change_meta(path, &e, 1, path);
            else ok = publish_chat(path);
        }
        if (!ok) DeleteFile(path);
        else ++*added;
        break;
    }
done:
    CloseHandle(src);
    return ok;
}

/* Reject direct self-import as well as the common long/short path alias.
   Each complete chat commits independently. Keep valid entries if a later
   file is damaged, and report partial failure along with the added count. */
static int import_folder(const TCHAR *source, int *added, int input, int output)
{
    TCHAR folder[MAX_PATH], from[MAX_PATH], path[MAX_PATH], other[MAX_PATH];
    WIN32_FIND_DATA fd;
    HANDLE search;
    char id[9] = {0};
    DWORD a, b, err;
    int n, i, ok = 1;
    if (!added) return 0;
    *added = 0;
    if (!source || (n = lstrlen(source)) < 3 || n > MAX_PATH-14 ||
        !valid_root(source) || !chat_storage(folder)) return 0;
    lstrcpy(from, source);
    if (*CharPrev(from, from+n) != TEXT('\\')) lstrcat(from, TEXT("\\"));
    if (!lstrcmpi(from, folder)) return 0;
    a = GetShortPathName(from, path, MAX_PATH);
    b = GetShortPathName(folder, other, MAX_PATH);
    if (a && b && a < MAX_PATH && b < MAX_PATH && !lstrcmpi(path, other)) return 0;
    lstrcpy(path, from); lstrcat(path, TEXT("*.aic"));
    search = FindFirstFile(path, &fd);
    if (search == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        if (lstrlen(fd.cFileName) != 12 || lstrcmpi(fd.cFileName+8, TEXT(".aic"))) continue;
        for (i = 0; i < 8 && hex_digit(fd.cFileName[i]); ++i) id[i] = (char)fd.cFileName[i];
        if (i != 8) continue;
        if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            !import_one(from, folder, id, added, input, output)) ok = 0;
    } while (FindNextFile(search, &fd));
    err = GetLastError();
    FindClose(search);
    return ok && err == ERROR_NO_MORE_FILES;
}

int chats_import(const TCHAR *source, int *added)
{
    return import_folder(source, added, OLD_CHAT, LIVE_CHAT);
}

int copy_encrypted_chats(const TCHAR *source, int *added, int exporting)
{
    return import_folder(source, added, restoring_backup() ? BACKUP_CHAT : LIVE_CHAT,
                        exporting ? BACKUP_CHAT : LIVE_CHAT);
}
