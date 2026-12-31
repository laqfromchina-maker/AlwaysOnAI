#include "../seed.h"

#define TOTAL_CHATS (CHAT_PAGE + 2)
static const char *const turns[][2] = {
    { "First 中文\r\n第二行", "日本語\n\"quoted\" \\ path" },
    { "再问一次\tCafé", "回答 😀\r\n끝" },
    { "Other", "separate conversation" }
};

typedef struct { int next, end, ok; } Visit;

static void verify_turn(const char *q, const char *a, void *data)
{
    Visit *v = (Visit *)data;
    if (v->next >= v->end || strcmp(q, turns[v->next][0]) || strcmp(a, turns[v->next][1]))
        v->ok = 0;
    ++v->next;
}

static int has_turns(const char *id, int count)
{
    Visit v = {0, count, 1};
    return chat_load(id, verify_turn, &v) && v.ok && v.next == count;
}

/* Force the archive update to fail after the new transcript has been copied.
   A failed rewind must leave neither a new conversation nor a staged file. */
static int blocked_rewind(const char *id, char result[9])
{
    TCHAR path[MAX_PATH];
    TCHAR *name = to_native(id);
    HANDLE lock;
    int ok;
    if (!name || !chat_storage(path) || lstrlen(path) > MAX_PATH-13) { free(name); return 0; }
    lstrcat(path, name);
    free(name);
    lstrcat(path, TEXT(".aim"));
    lock = CreateFile(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (lock == INVALID_HANDLE_VALUE) return 0;
    ok = !chat_branch(id, 1, 1, result);
    CloseHandle(lock);
    return ok;
}

static int organize_chats(ChatEntry *page, char ids[][9])
{
    ChatEntry e;
    char *source = ids[0], *fork = ids[TOTAL_CHATS], *back = ids[TOTAL_CHATS+1];
    int more;
    if (!chat_get(source, &e) || *e.group || e.pinned || e.archived ||
        !strstr(e.title, "First 中文")) return 0;
    strcpy(e.group, "工作");
    strcpy(e.title, "记录 甲");
    e.pinned = 1;
    if (!chat_set(&e) || !chat_get(source, &e) || !e.pinned ||
        strcmp(e.group, "工作") || strcmp(e.title, "记录 甲") ||
        chats_list(page, NULL, &more) != 2 || strcmp(page[0].id, source) ||
        chats_filter(page, NULL, &more, 0, "") != 1 || strcmp(page[0].id, ids[1]) ||
        chats_filter(page, NULL, &more, 0, "工") != 0) return 0;
    strcpy(e.group, "bad\nname");
    if (chat_set(&e) || chat_branch(source, 0, 0, fork) || chat_branch(source, 3, 1, back) ||
        !blocked_rewind(source, back) || !has_turns(source, 2) ||
        chats_list(page, NULL, &more) != 2 || chats_filter(page, NULL, &more, 1, NULL) ||
        !chat_branch(source, 1, 0, fork) || !strcmp(fork, source) || !has_turns(fork, 1) ||
        !chat_get(fork, &e) || strcmp(e.group, "工作") || e.pinned || e.archived ||
        !strstr(e.title, L10N("分支", "Branch")) || !strstr(e.title, "记录 甲") ||
        chats_filter(page, NULL, &more, 0, "工作") != 2 || strcmp(page[0].id, source) ||
        !has_turns(source, 2) || !chat_branch(source, 1, 1, back) ||
        !chat_get(back, &e) || !e.pinned || e.archived || strcmp(e.title, "记录 甲") ||
        strcmp(e.group, "工作") || !has_turns(back, 1) || !has_turns(source, 2) ||
        chats_filter(page, NULL, &more, 1, "工作") != 1 || strcmp(page[0].id, source) ||
        chats_list(page, NULL, &more) != 3 || strcmp(page[0].id, back)) return 0;
    if (!chat_delete(fork) || chat_get(fork, &e)) return 0;
    *fork = 0;
    if (!chat_delete(back)) return 0;
    *back = 0;
    if (!chat_get(source, &e) || !e.archived) return 0;
    e.archived = e.pinned = 0;
    e.title[0] = e.group[0] = 0;
    return chat_set(&e) && chat_get(source, &e) && !e.archived && !e.pinned &&
        !*e.group && strstr(e.title, "First 中文");
}

static int exercise_chats(ChatEntry *page, char ids[][9])
{
    Visit first = {0, 2, 1}, other = {2, 3, 1}, missing = {0, 0, 1};
    char bad[9] = "0000000Z", long_id[10], first_id[9];
    char seen[TOTAL_CHATS] = {0};
    int i, k, n, more = 1, total = 0;
    ChatEntry previous = {0};
    if (chats_list(page, NULL, &more) != 0 || more ||
        !chat_save(ids[0], turns[0][0], turns[0][1]) || strlen(ids[0]) != 8) return 0;
    strcpy(first_id, ids[0]);
    if (!chat_save(ids[1], turns[2][0], turns[2][1]) || !strcmp(ids[0], ids[1]) ||
        !chat_save(ids[0], turns[1][0], turns[1][1]) || strcmp(first_id, ids[0]) ||
        !chat_load(ids[0], verify_turn, &first) || !first.ok || first.next != first.end ||
        !chat_load(ids[1], verify_turn, &other) || !other.ok || other.next != other.end ||
        !organize_chats(page, ids)) return 0;

    /* Reject an overlong ID even when its prefix selects an existing chat. */
    strcpy(long_id, first_id); strcat(long_id, "0");
    if (chat_save(bad, "invalid", "id") || chat_load("123", verify_turn, &missing) ||
        chat_load(long_id, verify_turn, &missing) || chat_delete(long_id) ||
        !chat_delete(ids[1]) || chat_load(ids[1], verify_turn, &missing) || missing.next ||
        chats_list(page, NULL, &more) != 1 || more || strcmp(page[0].id, first_id) ||
        !strstr(page[0].title, "First 中文") || strchr(page[0].title, '\n')) return 0;
    ids[1][0] = 0;
    for (i = 1; i < TOTAL_CHATS; ++i)
        if (!chat_save(ids[i], "Page", "test")) return 0;

    /* Reuse the last row as the cursor. FAT may give every file the same time. */
    do {
        n = chats_list(page, total ? page + CHAT_PAGE - 1 : NULL, &more);
        if (n != (total ? 2 : CHAT_PAGE) || !!more != !total) return 0;
        for (i = 0; i < n; ++i) {
            LONG order = CompareFileTime(&previous.updated, &page[i].updated);
            if (total && (order < 0 || (!order && strcmp(previous.id, page[i].id) <= 0))) return 0;
            for (k = 0; k < TOTAL_CHATS && strcmp(ids[k], page[i].id); ++k) {}
            if (k == TOTAL_CHATS || seen[k]) return 0;
            seen[k] = 1;
            previous = page[i];
            ++total;
        }
    } while (more);
    if (total != TOTAL_CHATS || !chat_get(ids[0], &previous)) return 0;
    previous.pinned = 1;
    return chat_set(&previous) && chats_list(page, NULL, &more) == CHAT_PAGE && more &&
        !strcmp(page[0].id, ids[0]) &&
        chats_list(page, page+CHAT_PAGE-1, &more) == 2 && !more &&
        !page[0].pinned && !page[1].pinned;
}

/* Legacy fixtures live only inside the private test root. */
static int fixture(const TCHAR *path, const void *bytes, DWORD size)
{
    HANDLE f = CreateFile(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD n;
    int ok;
    if (f == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(f, bytes, size, &n, NULL) && n == size;
    CloseHandle(f);
    return ok;
}

static int ciphertext(const TCHAR *path, const char *needle)
{
    HANDLE f = CreateFile(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    char buf[2048];
    DWORD n;
    int ok;
    if (f == INVALID_HANDLE_VALUE) return 0;
    ok = ReadFile(f, buf, sizeof(buf)-1, &n, NULL) && n > 3 && n < sizeof(buf)-1;
    CloseHandle(f);
    if (!ok) return 0;
    buf[n] = 0;
    return !memcmp(buf, "A1.", 3) && !memchr(buf, 0, n) && !strstr(buf, needle);
}

static int import_test(const TCHAR *root, ChatEntry *page)
{
    static const char line[] = "{\"q\":\"Other\",\"a\":\"separate conversation\"}\r\n";
    static const char changed[] = "{\"q\":\"New\",\"a\":\"another turn\"}\n";
    static const char broken[] = "{\"q\":\"New\",\"a\":\"another turn\"}\nA1.invalid\n";
    TCHAR source[MAX_PATH], old[MAX_PATH], meta[MAX_PATH], active[MAX_PATH], current[MAX_PATH], info[MAX_PATH];
    char raw[293] = "AIM1";
    ChatEntry e;
    Visit v = {2, 3, 1};
    int ok = 0, more, n, added;
    if (!chat_storage(active)) return 0;
    lstrcpy(current, active); lstrcat(current, TEXT("ABCD1234.aic"));
    lstrcpy(info, active); lstrcat(info, TEXT("ABCD1234.aim"));
    active[lstrlen(active)-1] = 0;
    if (chats_import(active, &added) || added) return 0;
    lstrcpy(source, root); lstrcat(source, TEXT("\\restore"));
    if (!CreateDirectory(source, NULL)) return 0;
    lstrcpy(old, source); lstrcat(old, TEXT("\\ABCD1234.aic"));
    lstrcpy(meta, source); lstrcat(meta, TEXT("\\ABCD1234.aim"));
    raw[4] = 1;
    strcpy(raw+5, "Hidden title");
    strcpy(raw+197, "Test group");
    if (!fixture(old, line, sizeof(line)-1) || !fixture(meta, raw, sizeof(raw)) ||
        !chats_import(source, &added) || added != 1 ||
        !ciphertext(current, "separate conversation") || !ciphertext(info, "Hidden title") ||
        !chat_get("ABCD1234", &e) || !e.pinned || e.archived || strcmp(e.title, "Hidden title") ||
        strcmp(e.group, "Test group") || !chat_load("ABCD1234", verify_turn, &v) ||
        !v.ok || v.next != v.end || !chats_import(source, &added) || added) goto done;

    /* Restore an encrypted pair, then restore a conflicting legacy ID. */
    if (!DeleteFile(old) || !DeleteFile(meta) || !MoveFile(current, old) || !MoveFile(info, meta) ||
        !chats_import(source, &added) || added != 1 || !chat_get("ABCD1234", &e) ||
        !e.pinned || strcmp(e.group, "Test group") || !chats_import(source, &added) || added ||
        !DeleteFile(old) || !DeleteFile(meta) || !fixture(old, changed, sizeof(changed)-1) ||
        !chats_import(source, &added) || added != 1 || !chats_import(source, &added) || added ||
        chats_list(page, NULL, &more) != 2 || strcmp(page[0].id, "ABCD1234") ||
        strcmp(page[1].title, "New") || !DeleteFile(old) ||
        !fixture(old, broken, sizeof(broken)-1) || chats_import(source, &added) || added ||
        chats_list(page, NULL, &more) != 2) goto done;
    ok = 1;
done:
    DeleteFile(old); DeleteFile(meta);
    if (!RemoveDirectory(source)) ok = 0;
    n = chats_list(page, NULL, &more);
    if (n < 0 || more) ok = 0;
    while (n > 0) if (!chat_delete(page[--n].id)) ok = 0;
    return ok;
}

int chats_test(void)
{
    TCHAR folder[MAX_PATH], path[MAX_PATH], actual[MAX_PATH];
    char ids[TOTAL_CHATS+2][9] = {{0}};
    ChatEntry *page;
    DWORD n;
    int i, ok = 0;
    n = GetTempPath(MAX_PATH, path);
    if (!n || n > MAX_PATH - 50 || !GetTempFileName(path, TEXT("aic"), 0, folder) ||
        !DeleteFile(folder) || !CreateDirectory(folder, NULL)) return 0;
    page = calloc(CHAT_PAGE, sizeof(*page));
    chat_test_dir(folder);
    lstrcpy(path, folder); lstrcat(path, TEXT("\\AlwaysOnAI\\Chats\\"));
    /* Never enumerate or remove chats before checking the isolated store. */
    if (page && chat_storage(actual) && !lstrcmpi(path, actual)) {
        ok = import_test(folder, page) && exercise_chats(page, ids);
        for (i = 0; i < TOTAL_CHATS+2; ++i)
            if (*ids[i] && !chat_delete(ids[i])) ok = 0;
        path[lstrlen(path)-1] = 0;
        if (!RemoveDirectory(path)) ok = 0;
        lstrcpy(path, folder); lstrcat(path, TEXT("\\AlwaysOnAI"));
        if (!RemoveDirectory(path)) ok = 0;
    }
    chat_test_dir(NULL);
    free(page);
    if (!RemoveDirectory(folder)) ok = 0;
    return ok;
}
