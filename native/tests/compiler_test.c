#include "../seed.h"

#ifdef SEED_C
/* The test confirm() always declines. Only the fixed examples below use
   mode 2, in a fresh workspace. No network, real prompts or GUI needed. */
static int source_file(Job *j, const char *name, const char *text)
{
    char *out = NULL;
    int ok = file_tool(j, "write_file", name, text, "auto", NULL, &out) == 1;
    if (!ok && out) progress(j, out);
    free(out);
    return ok;
}

static int expect_cc(Job *j, const char *path, const char *action,
                     const char *arch, int expected, const char *marker)
{
    char *out = NULL;
    int rc = compile_c(j, path, action, arch, &out);
    int ok = rc == expected && out && *out && (!marker || strstr(out, marker));
    if (!ok) {
        char detail[80];
        wsprintfA(detail, "compile_c returned %d, expected %d", rc, expected);
        progress(j, detail);
        if (out) progress(j, out);
    }
    free(out);
    return ok;
}

/* The signature, COFF header and first WORD of the optional header have
   the same layout in both PE32 and PE32+ files. */
static int check_pe(const TCHAR *path, int x64)
{
    IMAGE_DOS_HEADER dos;
    IMAGE_FILE_HEADER header;
    DWORD n, signature;
    WORD magic;
    HANDLE h = CreateFile(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    int ok;
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = ReadFile(h, &dos, sizeof(dos), &n, NULL) && n == sizeof(dos) &&
        dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0 &&
        SetFilePointer(h, dos.e_lfanew, NULL, FILE_BEGIN) == (DWORD)dos.e_lfanew &&
        ReadFile(h, &signature, sizeof(signature), &n, NULL) && n == sizeof(signature) &&
        signature == IMAGE_NT_SIGNATURE &&
        ReadFile(h, &header, sizeof(header), &n, NULL) && n == sizeof(header) &&
        header.Machine == (x64 ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386) &&
        (header.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) &&
        !(header.Characteristics & IMAGE_FILE_DLL) && header.SizeOfOptionalHeader >= sizeof(magic) &&
        ReadFile(h, &magic, sizeof(magic), &n, NULL) && n == sizeof(magic) &&
        magic == (x64 ? IMAGE_NT_OPTIONAL_HDR64_MAGIC : IMAGE_NT_OPTIONAL_HDR32_MAGIC);
    CloseHandle(h);
    return ok;
}

/* Launch the exact file through Windows after compile_c has returned. */
static int exit_42(Job *j, const TCHAR *exe)
{
    TCHAR command[MAX_PATH + 4];
    STARTUPINFO si = {0};
    PROCESS_INFORMATION pi;
    DWORD code, flags = 0;
    int ok;
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
#ifdef UNICODE
    flags = CREATE_NO_WINDOW;
#endif
    lstrcpy(command, TEXT("\"")); lstrcat(command, exe); lstrcat(command, TEXT("\""));
    if (!check_pe(exe, 0) || !CreateProcess(exe, command, NULL, NULL, FALSE, flags,
                                      NULL, j->root, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    ok = WaitForSingleObject(pi.hProcess, 5000) == WAIT_OBJECT_0;
    if (!ok) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 2000);
    }
    ok = ok && GetExitCodeProcess(pi.hProcess, &code) && code == 42;
    CloseHandle(pi.hProcess);
    return ok;
}

/* A repeated build gets a new name. Only enumerate EXEs in the test's
   private directory, without assuming a particular collision suffix. */
static int no_exes(const TCHAR *folder, int clean)
{
    TCHAR path[MAX_PATH];
    WIN32_FIND_DATA data;
    HANDLE find;
    int ok = 1;
    lstrcpy(path, folder); lstrcat(path, TEXT("\\*.exe"));
    find = FindFirstFile(path, &data);
    if (find == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        if (!clean || (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            lstrlen(folder) + lstrlen(data.cFileName) + 2 > MAX_PATH) { ok = 0; break; }
        lstrcpy(path, folder); lstrcat(path, TEXT("\\")); lstrcat(path, data.cFileName);
        if (!DeleteFile(path)) ok = 0;
    } while (FindNextFile(find, &data));
    FindClose(find);
    return ok;
}

static int check_compiler(Job *j, const char *outside)
{
    static const char console[] =
        "#include <stdio.h>\r\n"
        "int main(void) { printf(\"6*7 = %d\\n\", 6*7); return 0; }\r\n";
    static const char gui[] =
        "#include <windows.h>\r\n"
        "int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPSTR c, int d) { return 0; }\r\n";
    static const char x64[] =
        "#include <stdio.h>\r\n"
        "int main(void) { printf(\"x64-%d\\n\", (int)sizeof(void *)); return 0; }\r\n";
    TCHAR exe[MAX_PATH];
    char host[32];
    DWORD n;
    const char *step = "Prepare C sources";
    j->mode = 2;
    if (!source_file(j, "answer.c", "int main(void) { return 6*7; }\r\n") ||
        !source_file(j, "bad.c", "int main(void) { return 1 + ; }\r\n") ||
        !source_file(j, "gui.c", gui)) goto fail;

    step = "Declined minimum and workspace approvals";
    j->mode = 0;
    if (!expect_cc(j, "answer.c", "build", NULL, -1, NULL)) goto fail;
    ResetEvent(j->cancel);
    j->mode = 1;
    if (!expect_cc(j, "answer.c", "run", NULL, -1, NULL)) goto fail;
    ResetEvent(j->cancel);
    if (!no_exes(j->root, 0)) goto fail;
    progress(j, "PASS  Declined approvals produced no EXE");

    step = "Workspace boundary, invalid action, invalid architecture and cancellation";
    j->mode = 2;
    if (!expect_cc(j, outside, "build", NULL, 0, NULL) ||
        !expect_cc(j, "../outside.c", "build", NULL, 0, NULL) ||
        !expect_cc(j, "answer.c", "invalid", NULL, 0, NULL) ||
        !expect_cc(j, "answer.c", "build", "invalid", 0, NULL)) goto fail;
    SetEvent(j->cancel);
    if (!expect_cc(j, "answer.c", "run", NULL, -1, NULL)) goto fail;
    ResetEvent(j->cancel);
    if (!no_exes(j->root, 0)) goto fail;
    progress(j, "PASS  Outside paths, invalid action/arch and cancellation blocked");

    step = "C syntax error";
    if (!expect_cc(j, "bad.c", "run", NULL, 0, NULL) || !no_exes(j->root, 0)) goto fail;
    progress(j, "PASS  Invalid C reported an error and produced no EXE");

    step = "Standalone x86 executable";
    lstrcpy(exe, j->root); lstrcat(exe, TEXT("\\answer.exe"));
    if (!expect_cc(j, "answer.c", NULL, NULL, 1, NULL) || !exit_42(j, exe)) goto fail;
    progress(j, "PASS  Standalone x86 PE32 answer.exe exited with 42");

    step = "Run fresh build without replacing original EXE";
    if (!source_file(j, "answer.c", console) ||
        !expect_cc(j, "answer.c", "run", "x86", 1, "6*7 = 42") || !exit_42(j, exe)) goto fail;
    progress(j, "PASS  New program stdout: 6*7 = 42. Original EXE preserved");

    step = "WinMain compilation";
    lstrcpy(exe, j->root); lstrcat(exe, TEXT("\\gui.exe"));
    if (!expect_cc(j, "gui.c", "build", "x86", 1, NULL) || !check_pe(exe, 0)) goto fail;
    progress(j, "PASS  windows.h and WinMain compiled without launching a GUI");

    step = "Cross-compile x64 executable";
    lstrcpy(exe, j->root); lstrcat(exe, TEXT("\\x64.exe"));
    if (!source_file(j, "x64.c", x64) ||
        !expect_cc(j, "x64.c", "build", "x64", 1, NULL) || !check_pe(exe, 1)) goto fail;
    progress(j, "PASS  x64.exe is an AMD64 PE32+ executable");
    n = GetEnvironmentVariableA("PROCESSOR_ARCHITEW6432", host, sizeof(host));
    if (n && n < sizeof(host) && !lstrcmpiA(host, "AMD64")) {
        step = "Run x64 executable on AMD64 Windows";
        if (!expect_cc(j, "x64.c", "run", "x64", 1, "x64-8")) goto fail;
        progress(j, "PASS  x64 program stdout: x64-8");
    } else progress(j, "SKIP  x64 execution requires AMD64 Windows");
    return 1;
fail:
    progress(j, step);
    return 0;
}

int compiler_test(void)
{
    TCHAR temp[MAX_PATH], folder[MAX_PATH], file[MAX_PATH];
    Job j = {0};
    char *outside;
    int ok = 0;
    DWORD n = GetTempPath(MAX_PATH, temp);
    if (!n || n > MAX_PATH - 64 || !GetTempFileName(temp, TEXT("aoc"), 0, folder) ||
        !DeleteFile(folder) || !CreateDirectory(folder, NULL)) return 0;
    j.cancel = CreateEvent(NULL, TRUE, FALSE, NULL);
    j.tools = 1; j.mode = 2;
    lstrcpy(j.root, folder);
    if (j.cancel && source_file(&j, "outside.c", "int main(void) { return 0; }\r\n")) {
        lstrcpy(file, folder); lstrcat(file, TEXT("\\outside.c"));
        outside = to_utf8(file);
        lstrcat(j.root, TEXT("\\C Project"));
        if (outside && CreateDirectory(j.root, NULL)) {
            ok = check_compiler(&j, outside);
            lstrcpy(file, j.root); lstrcat(file, TEXT("\\answer.c")); DeleteFile(file);
            lstrcpy(file, j.root); lstrcat(file, TEXT("\\bad.c")); DeleteFile(file);
            lstrcpy(file, j.root); lstrcat(file, TEXT("\\gui.c")); DeleteFile(file);
            lstrcpy(file, j.root); lstrcat(file, TEXT("\\x64.c")); DeleteFile(file);
            if (!no_exes(j.root, 1) || !RemoveDirectory(j.root)) ok = 0;
        }
        free(outside);
    }
    if (j.cancel) CloseHandle(j.cancel);
    lstrcpy(file, folder); lstrcat(file, TEXT("\\outside.c")); DeleteFile(file);
    if (!no_exes(folder, 0)) { no_exes(folder, 1); ok = 0; }
    if (!RemoveDirectory(folder)) ok = 0;
    return ok;
}
#endif
