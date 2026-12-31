#include "../seed.h"

int instructions_io(Job *j, const char *old, const char *next, char **out);

static int expect_text(const char *expected)
{
    char *s = global_instructions();
    int ok = expected ? s && !strcmp(s, expected) : s == NULL;
    free(s);
    return ok;
}

static int expect_save(Job *j, const char *old, const char *next, int expected)
{
    char *out = NULL;
    int ok = instructions_io(j, old, next, &out) == expected;
    free(out);
    return ok;
}

static int generic_write(Job *j, const char *path, int edit, int expected)
{
    char *out = NULL;
    int rc = file_tool(j, edit ? "edit_file" : "write_file", path, "changed", "utf8",
                       edit ? "KEEP" : NULL, &out);
    int ok = rc == expected && out && (expected || strstr(out, "write_instructions"));
    free(out);
    return ok;
}

static int bad_file(Job *j, const TCHAR *path, const char *bytes, DWORD size)
{
    HANDLE h;
    DWORD n;
    int ok;
    if (!DeleteFile(path)) return 0;
    h = CreateFile(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(h, bytes, size, &n, NULL) && n == size;
    CloseHandle(h);
    return ok && expect_text(NULL) && expect_save(j, NULL, "replace", 0) && expect_text(NULL);
}

static int exercise(Job *j, const TCHAR *file)
{
    static const char initial[] = "\xef\xbb\xbfKEEP\r\n中文";
    TCHAR alias[MAX_PATH];
    DWORD n;
    char *out = NULL, *path, *large;
    int ok, mode;
    j->mode = 2;
    if (!expect_text("") || !generic_write(j, "AlwaysOnAI/AGENT.md", 0, 0) ||
        !generic_write(j, "AGENT.md", 0, 1) || !expect_text("") ||
        !expect_save(j, NULL, initial, 1) || !expect_text(initial + 3) ||
        !generic_write(j, "alwaysOnAi/Agent.md", 1, 0)) return 0;
    n = GetShortPathName(file, alias, MAX_PATH);
    if (n && n < MAX_PATH) {
        path = to_utf8(alias);
        ok = path && generic_write(j, path, 0, 0);
        free(path);
        if (!ok) return 0;
    }
    ok = instructions_tool(j, "read_instructions", NULL, &out) == 1 && out && !strcmp(out, initial + 3);
    free(out);
    if (!ok) return 0;
    /* The test confirm() signals cancel. Even mode 2 must get here. */
    for (mode = 0; mode <= 2; ++mode) {
        j->mode = mode; out = NULL;
        ok = instructions_tool(j, "write_instructions", "changed", &out) == -1 &&
             WaitForSingleObject(j->cancel, 0) == WAIT_OBJECT_0 && expect_text(initial + 3);
        free(out);
        ResetEvent(j->cancel);
        if (!ok) return 0;
    }
    if (!expect_save(j, "stale", "new", 0) || !expect_text(initial + 3)) return 0;
    large = malloc(8194);
    if (!large) return 0;
    memset(large, 'x', 8193); large[8192] = 0; large[8193] = 0;
    ok = expect_save(j, initial, large, 1) && expect_text(large) &&
         expect_save(j, large, "", 1) && expect_text("");
    large[8192] = 'x';
    ok = ok && expect_save(j, "", large, 0) && expect_text("") &&
         bad_file(j, file, large, 8193) && bad_file(j, file, "\xc0\x80", 2) &&
         bad_file(j, file, "a\0b", 3);
    free(large);
    return ok;
}

int instructions_test(void)
{
    TCHAR saved[MAX_PATH] = {0}, temp[MAX_PATH], path[MAX_PATH], check[MAX_PATH];
    const TCHAR *restore = saved;
    Job j = {0};
    DWORD n;
    int ok = 0;
    SetLastError(ERROR_SUCCESS);
    n = GetEnvironmentVariable(TEXT("APPDATA"), saved, MAX_PATH);
    if (n >= MAX_PATH) return 0;
    if (!n && GetLastError() == ERROR_ENVVAR_NOT_FOUND) restore = NULL;
    else if (!n && GetLastError() != ERROR_SUCCESS) return 0;
    n = GetTempPath(MAX_PATH, temp);
    if (!n || n > MAX_PATH - 64 || !valid_root(temp) ||
        !GetTempFileName(temp, TEXT("agi"), 0, j.root) || !DeleteFile(j.root) ||
        !CreateDirectory(j.root, NULL)) return 0;
    j.cancel = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (j.cancel && SetEnvironmentVariable(TEXT("APPDATA"), j.root)) {
        n = GetEnvironmentVariable(TEXT("APPDATA"), check, MAX_PATH);
        if (n && n < MAX_PATH && !lstrcmp(check, j.root)) {
            lstrcpy(path, j.root); lstrcat(path, TEXT("\\AlwaysOnAI\\AGENT.md"));
            ok = exercise(&j, path);
            DeleteFile(path);
            lstrcpy(path, j.root); lstrcat(path, TEXT("\\AlwaysOnAI"));
            RemoveDirectory(path);
            lstrcpy(path, j.root); lstrcat(path, TEXT("\\AGENT.md"));
            DeleteFile(path);
        }
        if (!SetEnvironmentVariable(TEXT("APPDATA"), restore)) ok = 0;
    }
    if (j.cancel) CloseHandle(j.cancel);
    if (!RemoveDirectory(j.root)) ok = 0;
    return ok;
}
