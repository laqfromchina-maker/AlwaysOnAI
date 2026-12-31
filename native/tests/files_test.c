#include "../seed.h"

/* The host's confirm() denies all prompts. Both the workspace and its
   similarly named sibling are owned by this single disposable test. */
static int expect_file(Job *j, const char *name, const char *path, const char *text,
        const char *encoding, const char *old, int expected, const char *result)
{
    char *out = NULL;
    int rc = file_tool(j, name, path, text, encoding, old, &out);
    int ok = rc == expected && out && (result ? !strcmp(out, result) : *out != 0);
    free(out);
    return ok;
}

static int raw_file(TCHAR *path, const char *bytes, DWORD length, int write)
{
    char data[32];
    DWORD n;
    HANDLE file = CreateFile(path, write ? GENERIC_WRITE : GENERIC_READ, 0, NULL,
        write ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    int ok;
    if (file == INVALID_HANDLE_VALUE) return 0;
    if (write) ok = WriteFile(file, bytes, length, &n, NULL) && n == length;
    else ok = ReadFile(file, data, sizeof(data), &n, NULL) && n == length && !memcmp(bytes, data, n);
    CloseHandle(file);
    return ok;
}

static int contents_test(Job *j, TCHAR *file)
{
    const char *name = "sub/readme.txt";
    char *large;
    int ok;
    j->mode = 1;
    if (!expect_file(j, "write_file", name, "甲\r\n乙", "auto", NULL, 1, NULL) ||
        !raw_file(file, "\xef\xbb\xbf甲\r\n乙", 11, 0) ||
        !expect_file(j, "list_files", ".", NULL, NULL, NULL, 1, "sub/\r\n") ||
        !expect_file(j, "read_file", "./sub\\readme.txt", NULL, NULL, NULL, 1, "甲\r\n乙") ||
        !expect_file(j, "edit_file", name, "丙", NULL, "乙", 1, NULL) ||
        !expect_file(j, "read_file", name, NULL, NULL, NULL, 1, "甲\r\n丙") ||
        !expect_file(j, "edit_file", name, "x", NULL, "乙", 0, NULL) ||
        !expect_file(j, "edit_file", name, "x", NULL, "", 0, NULL) ||
        !expect_file(j, "write_file", name, "aaa", "utf8", NULL, 1, NULL) ||
        !expect_file(j, "edit_file", name, "x", NULL, "aa", 0, NULL) ||
        !raw_file(file, "aaa", 3, 0) ||
        !expect_file(j, "edit_file", name, "", NULL, "aaa", 1, NULL) ||
        !expect_file(j, "read_file", name, NULL, NULL, NULL, 1, "")) return 0;
    if (IsValidCodePage(936) &&
        (!expect_file(j, "write_file", name, "中文", "gbk", NULL, 1, NULL) ||
         !expect_file(j, "edit_file", name, "国", NULL, "文", 1, NULL) ||
         !expect_file(j, "write_file", name, "😀", "auto", NULL, 0, NULL) ||
         !raw_file(file, "\xd6\xd0\xb9\xfa", 4, 0))) return 0;
    if (!raw_file(file, "\xff\xfe\x2d\x4e", 4, 1) ||
        !expect_file(j, "edit_file", name, "文", NULL, "中", 1, NULL) ||
        !raw_file(file, "\xff\xfe\x87\x65", 4, 0) ||
        !raw_file(file, "\xfe\xff\x4e\x2d", 4, 1) ||
        !expect_file(j, "edit_file", name, "文", NULL, "中", 1, NULL) ||
        !raw_file(file, "\xfe\xff\x65\x87", 4, 0) ||
        !raw_file(file, "\xef\xbb\xbf\xff", 4, 1) ||
        !expect_file(j, "read_file", name, NULL, NULL, NULL, 0, NULL) ||
        !raw_file(file, "a\0b", 3, 1) ||
        !expect_file(j, "write_file", name, "x", "utf8", NULL, 0, NULL) ||
        !raw_file(file, "a\0b", 3, 0) || !raw_file(file, "ok", 2, 1)) return 0;
    large = malloc(24578);
    if (!large) return 0;
    memset(large, 'x', 24577); large[24577] = 0;
    ok = expect_file(j, "write_file", name, large, "utf8", NULL, 0, NULL) &&
         raw_file(file, "ok", 2, 0) && raw_file(file, large, 24577, 1) &&
         expect_file(j, "read_file", name, NULL, NULL, NULL, 0, NULL) && raw_file(file, "ok", 2, 1);
    free(large);
    return ok;
}

static int policy_test(Job *j, const TCHAR *sibling)
{
    const char *invalid[] = { "a/../b", "../outside.txt", "..\\x", "C:input", "\\root",
        "//host/share", "note.txt:ads", "coN .txt", "NUL", "PRN", "Lpt3", "com¹", "new.\\x", "a " };
    const char *name = "sub/readme.txt";
    TCHAR full[MAX_PATH];
    char *local = NULL, *path = NULL;
    int ok, i;
    j->mode = 0;
    if (!expect_file(j, "read_file", name, NULL, NULL, NULL, -1, NULL)) return 0;
    ResetEvent(j->cancel);
    if (!expect_file(j, "edit_file", name, "no", NULL, "ok", -1, NULL)) return 0;
    ResetEvent(j->cancel);
    j->mode = 1;
    for (i = 0; i < (int)(sizeof(invalid) / sizeof(invalid[0])); ++i)
        if (!expect_file(j, "read_file", invalid[i], NULL, NULL, NULL, 0, NULL)) return 0;
    ok = read_local(j, name, full, &local) == 1 && local && !strcmp(local, "ok");
    free(local);
    if (!ok) return 0;
    path = to_utf8(sibling);
    if (!path) return 0;
    ok = expect_file(j, "write_file", path, "no", "utf8", NULL, -1, NULL) &&
        GetFileAttributes(sibling) == INVALID_FILE_ATTRIBUTES;
    ResetEvent(j->cancel);
    j->mode = 2;
    local = NULL;
    ok = ok && expect_file(j, "write_file", path, "sibling", "utf8", NULL, 1, NULL) &&
        expect_file(j, "read_file", path, NULL, NULL, NULL, 1, "sibling") &&
        read_local(j, path, full, &local) == 0;
    free(local); free(path);
    SetEvent(j->cancel);
    return ok && expect_file(j, "write_file", name, "no", "auto", NULL, -1, NULL);
}

int files_test(void)
{
    TCHAR temp[MAX_PATH], folder[MAX_PATH], file[MAX_PATH], sibling[MAX_PATH];
    Job *j = calloc(1, sizeof(Job));
    DWORD n;
    int ok = 0;
    if (!j) return 0;
    j->cancel = CreateEvent(NULL, TRUE, FALSE, NULL);
    n = GetTempPath(MAX_PATH, temp);
    if (!j->cancel || !n || n > MAX_PATH - 56 || !GetTempFileName(temp, TEXT("aft"), 0, folder) ||
        !DeleteFile(folder) || !CreateDirectory(folder, NULL)) goto done;
    lstrcpy(j->root, folder); lstrcat(j->root, TEXT("\\work"));
    if (CreateDirectory(j->root, NULL)) {
        lstrcpy(file, j->root); lstrcat(file, TEXT("\\sub\\readme.txt"));
        lstrcpy(sibling, folder); lstrcat(sibling, TEXT("\\work-other.txt"));
        ok = valid_root(j->root) && contents_test(j, file) && policy_test(j, sibling);
        DeleteFile(file); DeleteFile(sibling);
        lstrcpy(file, j->root); lstrcat(file, TEXT("\\sub"));
        RemoveDirectory(file);
        if (!RemoveDirectory(j->root)) ok = 0;
    }
    if (!RemoveDirectory(folder)) ok = 0;
done:
    if (j->cancel) CloseHandle(j->cancel);
    free(j);
    return ok;
}
