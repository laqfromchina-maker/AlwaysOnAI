#include "../seed.h"

/* The test harness denies every confirm(). Only the disposable test script
   below runs under mode 2. No GUI process or network requests are needed. */
static int check_desktop(Job *j, const char *name, const char *app, const char *path,
                         int expected, const char *marker)
{
    char *out = NULL;
    int result = desktop_tool(j, name, app, path, "sample", &out);
    int ok = result == expected && out && *out && (!marker ||
        (strstr(out, marker) && strstr(out, "截断") && strlen(out) < 4300));
    free(out);
    return ok;
}

int desktop_test(void)
{
    static const char source[] = "WScript.StdOut.WriteLine(\"hello\\u4e2d\");\r\n"
        "WScript.StdOut.Write(new Array(20001).join(\"x\"));\r\n";
    TCHAR temp[MAX_PATH], file[MAX_PATH];
    DWORD n;
    HANDLE h;
    Job *j = (Job *)calloc(1, sizeof(Job));
    int ok = 0;
    if (!j) return 0;
    j->cancel = CreateEvent(NULL, TRUE, FALSE, NULL);
    n = GetTempPath(MAX_PATH, temp);
    if (!j->cancel || !n || n >= MAX_PATH - 30 || !GetTempFileName(temp, _T("aot"), 0, j->root) ||
        !DeleteFile(j->root) || !CreateDirectory(j->root, NULL)) goto done;
    lstrcpy(file, j->root); lstrcat(file, _T("\\hello.js"));
    h = CreateFile(file, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) goto folder;
    ok = WriteFile(h, source, sizeof(source) - 1, &n, NULL) && n == sizeof(source) - 1;
    CloseHandle(h);
    ok = ok && check_desktop(j, "launch_app", "other", "", 0, NULL) &&
        check_desktop(j, "launch_app", "calc", "arg", 0, NULL) &&
        check_desktop(j, "insert_text", "", "", 0, NULL) &&
        check_desktop(j, "run_script", "", "hello.txt", 0, NULL) &&
        check_desktop(j, "run_script", "", "hello.js", -1, NULL);
    ResetEvent(j->cancel);
    j->mode = 1;
    ok = ok && check_desktop(j, "run_script", "", "hello.js", -1, NULL);
    ResetEvent(j->cancel);
    j->mode = 2;
    ok = ok && check_desktop(j, "run_script", "", "missing.js", 0, NULL) &&
        check_desktop(j, "run_script", "", "hello.js", 1, "hello中");
    SetEvent(j->cancel);
    ok = ok && check_desktop(j, "run_script", "", "hello.js", -1, NULL);
    if (!DeleteFile(file)) ok = 0;
folder:
    if (!RemoveDirectory(j->root)) ok = 0;
done:
    if (j->cancel) CloseHandle(j->cancel);
    free(j);
    return ok;
}
