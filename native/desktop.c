#include "seed.h"

/* Keep child processes on explicit system paths; never invoke a command shell. */
static int answer(char **out, int code, const char *message)
{
    *out = dupstr(message);
    return *out ? code : 0;
}

static int stopped(Job *j)
{
    return j->cancel && WaitForSingleObject(j->cancel, 0) != WAIT_TIMEOUT;
}

static int permit(Job *j, const char *title, char *preview)
{
    int ok = preview && !stopped(j) && (j->mode == 2 || confirm(j, title, preview) == 1);
    free(preview);
    return ok && !stopped(j);
}

static int exe_in_dir(TCHAR *exe, UINT n, const TCHAR *name)
{
    DWORD flags;
    if (!n || n >= MAX_PATH - 16) return 0;
    lstrcat(exe, _T("\\"));
    lstrcat(exe, name);
    flags = GetFileAttributes(exe);
    return flags != INVALID_FILE_ATTRIBUTES && !(flags & FILE_ATTRIBUTE_DIRECTORY);
}

static int system_exe(TCHAR *exe, const TCHAR *name)
{
    if (exe_in_dir(exe, GetSystemDirectory(exe, MAX_PATH), name)) return 1;
    /* Classic Windows can install desktop accessories directly in %windir%.
       Never search the user's working directory or PATH. */
    return exe_in_dir(exe, GetWindowsDirectory(exe, MAX_PATH), name);
}

static void decimal(DWORD value, char *s)
{
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (n) *s++ = tmp[--n];
    *s = 0;
}

static HWND classic_edit(HWND window, DWORD pid)
{
    TCHAR cls[32];
    HWND child;
    DWORD actual;
    if (!window || !pid || !GetWindowThreadProcessId(window, &actual) || actual != pid ||
        !GetClassName(window, cls, 32) || lstrcmpi(cls, _T("Notepad"))) return NULL;
    child = FindWindowEx(window, NULL, _T("Edit"), NULL);
    if (!child || !GetWindowThreadProcessId(child, &actual) || actual != pid) return NULL;
    return child;
}

static BOOL CALLBACK bind_editor(HWND window, LPARAM param)
{
    Job *j = (Job *)param;
    j->edit = classic_edit(window, j->editor_pid);
    return !j->edit;
}

static int launch(Job *j, const char *app, const char *path, char **out)
{
    TCHAR exe[MAX_PATH], file[MAX_PATH], command[2 * MAX_PATH + 10], sysdir[MAX_PATH];
    UINT n;
    STARTUPINFO si;
    PROCESS_INFORMATION pi;
    int note = app && !strcmp(app, "notepad"), has_file = path && *path;
    char *source = NULL, *label, *preview;
    if (!note && (!app || strcmp(app, "calc") || has_file))
        return answer(out, 0, L10N("仅支持 notepad 和不带参数的 calc。",
                                    "Use notepad or calc. Only notepad accepts a file."));
    if (!system_exe(exe, note ? _T("notepad.exe") : _T("calc.exe")))
        return answer(out, 0, L10N("系统目录中没有此应用，无法启动。", "App missing from Windows system folders."));
    label = to_utf8(exe);
    preview = label ? join(label, has_file ? L10N("\r\n打开工作区文件\r\n", "\r\nOpen workspace file\r\n") : "",
                           has_file ? path : "", NULL) : NULL;
    free(label);
    if (!permit(j, L10N("启动应用", "Start app"), preview))
        return answer(out, -1, L10N("已取消启动。", "Launch canceled."));
    lstrcpy(command, _T("\""));
    lstrcat(command, exe);
    lstrcat(command, _T("\""));
    if (has_file) {
        int rc = read_local(j, path, file, &source);
        if (rc != 1) { *out = source; return rc; }
        free(source);
        lstrcat(command, _T(" \""));
        lstrcat(command, file);
        lstrcat(command, _T("\""));
    }
    if (stopped(j)) return answer(out, -1, L10N("已取消启动。", "Launch canceled."));
    memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    n = GetSystemDirectory(sysdir, MAX_PATH);
    if (!n || n >= MAX_PATH ||
        !CreateProcess(exe, command, NULL, NULL, FALSE, 0, NULL, sysdir, &si, &pi))
        return answer(out, 0, L10N("系统无法启动所选应用。", "Windows could not start this app."));
    if (note) {
        j->edit = NULL; j->editor_pid = 0; j->edit_len = 0;
        if (!has_file && !WaitForInputIdle(pi.hProcess, 2500) &&
            WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) {
            j->editor_pid = pi.dwProcessId;
            EnumWindows(bind_editor, (LPARAM)j);
            if (!j->edit) j->editor_pid = 0;
        }
    }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    if (!note) return answer(out, 1, L10N("已启动计算器。", "Calculator started."));
    if (has_file) return answer(out, 1, L10N("已请求记事本打开文件。", "Asked Notepad to open the file."));
    return answer(out, 1, j->edit ?
        L10N("已启动经典记事本，可追加文字。", "Classic Notepad is ready for text.") :
        L10N("已请求启动记事本。未识别到独立经典编辑框，不能追加文字。",
             "Requested Notepad. No separate classic editor found. Cannot append text."));
}

/* Ask only for length, never text. No clipboard, focus changes or keystrokes. */
static int check_target(HWND edit, DWORD pid, int length)
{
    DWORD_PTR count;
    return edit && classic_edit(GetParent(edit), pid) == edit &&
        SendMessageTimeout(edit, WM_GETTEXTLENGTH, 0, 0, SMTO_ABORTIFHUNG, 1500, &count) &&
        count == (DWORD_PTR)length;
}

static int insert(Job *j, const char *text, char **out)
{
    DWORD pid = j->editor_pid;
    HWND edit = j->edit;
    int pos = j->edit_len, n, ok;
    char *lines, *s, *preview, number[12];
    TCHAR *value;
    DWORD_PTR ignored;
    if (!text || !*text || strlen(text) > 12000)
        return answer(out, 0, L10N("请输入不超过 12000 字节的纯文本。", "Enter 1 to 12000 bytes of plain text."));
    if (!edit || !pid || classic_edit(GetParent(edit), pid) != edit)
        return answer(out, 0, L10N("请先用本助手启动空白经典记事本。",
                                    "Use this assistant to open a blank classic Notepad window first."));
    s = lines = (char *)malloc(2 * strlen(text) + 1);
    if (!lines) return answer(out, 0, L10N("内存不足。", "Out of memory."));
    while (*text) {
        if (*text == '\r' || *text == '\n') {
            if (*text == '\r' && text[1] == '\n') ++text;
            *s++ = '\r'; *s++ = '\n';
        } else *s++ = *text;
        ++text;
    }
    *s = 0;
    value = to_native(lines);
    if (!value) { free(lines); return answer(out, 0, L10N("系统无法显示这些字符。", "Unsupported characters.")); }
    decimal(pid, number);
    preview = join(L10N("请核实记事本当前文档。目标进程 ", "Check the open Notepad document in process "),
                   number, L10N("，仅追加文字，不保存。\r\n\r\n", ". Append text without saving.\r\n\r\n"), lines, NULL);
    free(lines);
    if (!permit(j, L10N("追加文字", "Append text"), preview)) {
        free(value); return answer(out, -1, L10N("已取消追加。", "Append canceled."));
    }
    n = lstrlen(value);
    ok = edit == j->edit && pid == j->editor_pid && pos >= 0 && pos <= 0x7fffffff - n &&
        check_target(edit, pid, pos) &&
        SendMessageTimeout(edit, EM_SETSEL, pos, pos, SMTO_ABORTIFHUNG, 1500, &ignored) &&
        check_target(edit, pid, pos) &&
        SendMessageTimeout(edit, EM_REPLACESEL, TRUE, (LPARAM)value, SMTO_ABORTIFHUNG, 1500, &ignored) &&
        check_target(edit, pid, pos + n);
    free(value);
    if (!ok) return answer(out, 0, L10N("编辑框或文档已变化，或控件不兼容。请核对目标内容。",
        "The editor or document changed, or the control is unsupported. Check the text."));
    j->edit_len = pos + n;
    return answer(out, 1, L10N("已向记事本追加文字，未保存。", "Appended text to Notepad without saving."));
}

/* Create a fresh UTF-16LE snapshot. Verify every byte after reopening with
   read sharing only, then keep that handle open until cscript has exited. */
static HANDLE snapshot(TCHAR *file, const WCHAR *source, int js)
{
    DWORD size = 0, wrote, n, i, offset;
    DWORD stamp = GetTickCount() ^ GetCurrentProcessId() ^ GetCurrentThreadId();
    WCHAR bom = 0xfeff;
    BYTE buf[256];
    HANDLE f = INVALID_HANDLE_VALUE;
    while (source[size]) ++size;
    size *= 2;
    n = GetTempPath(MAX_PATH, file);
    if (n < 3 || n >= MAX_PATH - 14 || file[1] != ':' || !valid_root(file)) return f;
    for (i = 0; i < 32; ++i, ++stamp) {
        int k;
        lstrcpy(file + n, _T("ao000000"));
        for (k = 0; k < 6; ++k)
            file[n + 2 + k] = _T("0123456789abcdef")[(stamp >> (4 * k)) & 15];
        lstrcat(file, js ? _T(".js") : _T(".vbs"));
        f = CreateFile(file, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) break;
    }
    if (f == INVALID_HANDLE_VALUE) return f;
    if (!WriteFile(f, &bom, 2, &wrote, NULL) || wrote != 2 ||
        !WriteFile(f, source, size, &wrote, NULL) || wrote != size) goto bad;
    CloseHandle(f);
    f = CreateFile(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE || GetFileSize(f, NULL) != size + 2 ||
        !ReadFile(f, buf, 2, &n, NULL) || n != 2 || buf[0] != 0xff || buf[1] != 0xfe) goto bad;
    for (offset = 0; offset < size; offset += n) {
        DWORD chunk = size - offset > sizeof(buf) ? sizeof(buf) : size - offset;
        if (!ReadFile(f, buf, chunk, &n, NULL) || n != chunk ||
            memcmp(buf, (const BYTE *)source + offset, n)) goto bad;
    }
    return f;
bad:
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    DeleteFile(file);
    return INVALID_HANDLE_VALUE;
}

#define OUTPUT_BYTES 8192
static char *program_output(char *bytes, DWORD used)
{
    DWORD i;
    int n;
    WCHAR *wide;
    char *text=NULL;
    for(i=0;i<used;i++) if(!bytes[i]) bytes[i]=' ';
    bytes[used]=0;
    if(utf8_valid(bytes,used)) return dupstr(bytes);
    n=MultiByteToWideChar(CP_ACP,0,bytes,-1,NULL,0);
    wide=n ? malloc(n*sizeof(WCHAR)) : NULL;
    if(wide && MultiByteToWideChar(CP_ACP,0,bytes,-1,wide,n)) text=wide_utf8(wide);
    free(wide);
    return text;
}

static int collect(Job *j, HANDLE process, HANDLE pipe, int script_output, char **out)
{
    DWORD start = GetTickCount(), read, avail, used = 0, code, count, i;
    BYTE buf[512];
    WCHAR *output = (WCHAR *)calloc(1, OUTPUT_BYTES + 2);
    int truncated = 0, ended = 0, cancelled = 0;
    const char *problem = L10N("无法读取进程输出。", "Cannot read process output.");
    char *text, number[12];
    if (!output) { problem = L10N("内存不足。", "Out of memory."); goto stop; }
    for (;;) {
        if (stopped(j)) { cancelled = 1; problem = L10N("已停止进程。", "Process stopped."); goto stop; }
        if ((DWORD)(GetTickCount() - start) >= 15000) {
            problem = L10N("运行超时（15 秒）。", "Process timed out after 15s."); goto stop;
        }
        avail = 0;
        if (!PeekNamedPipe(pipe, NULL, 0, NULL, &avail, NULL) && GetLastError() != ERROR_BROKEN_PIPE)
            goto stop;
        if (!avail) {
            if (ended) break;
            ended = WaitForSingleObject(process, 30) == WAIT_OBJECT_0;
            continue;
        }
        if (!ReadFile(pipe, buf, avail < sizeof(buf) ? avail : sizeof(buf), &read, NULL)) goto stop;
        if (read > OUTPUT_BYTES - used) { read = OUTPUT_BYTES - used; truncated = 1; }
        memcpy((BYTE *)output + used, buf, read);
        used += read;
    }
    if (!GetExitCodeProcess(process, &code)) goto stop;
    if(script_output) {
        count = used / 2;
        if (count && output[count - 1] >= 0xd800 && output[count - 1] <= 0xdbff) --count;
        for (i = 0; i < count; ++i) if (!output[i]) output[i] = ' ';
        output[count] = 0;
        text = wide_utf8(output);
    } else text = program_output((char *)output,used);
    free(output);
    decimal(code, number);
    *out = join(L10N("退出码 ", "Exit code "), number,
                code && script_output ? L10N("。请检查 WSH 引擎和脚本内容。", ". Check the WSH engine and script.") : "",
                "\r\n", text ? text : L10N("输出编码不兼容。", "Unsupported output encoding."),
                truncated ? L10N("\r\n[输出已截断]", "\r\n[Output truncated]") : "", NULL);
    free(text);
    return *out && code == 0;
stop:
    free(output);
    if (!ended) { TerminateProcess(process, 1); WaitForSingleObject(process, 2000); }
    return answer(out, cancelled ? -1 : 0, problem);
}

/* Capture stdout/stderr without a shell. The compiler uses its private
   folder and fixed relative names, even if the workspace is Unicode. */
int run_child(Job *j, const TCHAR *exe, TCHAR *command, const TCHAR *cwd, int script_output, char **out)
{
    HANDLE pipe = NULL, tmp = NULL, writer = NULL, input = INVALID_HANDLE_VALUE;
    HANDLE self = GetCurrentProcess();
    SECURITY_ATTRIBUTES sa;
    STARTUPINFO si;
    PROCESS_INFORMATION pi;
    int result = 0;
    DWORD flags = 0;
#ifdef UNICODE
    flags = CREATE_NO_WINDOW;
#endif
    sa.nLength = sizeof(sa); sa.lpSecurityDescriptor = NULL; sa.bInheritHandle = TRUE;
    input = CreateFile(_T("NUL"), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (input == INVALID_HANDLE_VALUE || !CreatePipe(&pipe, &tmp, NULL, 0) ||
        !DuplicateHandle(self, tmp, self, &writer, 0, TRUE, DUPLICATE_SAME_ACCESS)) goto done;
    CloseHandle(tmp); tmp = NULL;
    memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    si.hStdInput = input; si.hStdOutput = si.hStdError = writer;
    if (stopped(j)) { result = answer(out, -1, L10N("已取消。", "Canceled.")); goto done; }
    if (!CreateProcess(exe, command, NULL, NULL, TRUE, flags, NULL, cwd, &si, &pi)) goto done;
    CloseHandle(pi.hThread);
    CloseHandle(writer); writer = NULL;
    result = collect(j, pi.hProcess, pipe, script_output, out);
    CloseHandle(pi.hProcess);
done:
    if (pipe) CloseHandle(pipe);
    if (tmp) CloseHandle(tmp);
    if (writer) CloseHandle(writer);
    if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    if (!*out) return answer(out, 0, L10N("无法启动进程，请检查系统兼容性和运行权限。",
        "Cannot start process. Check system compatibility and permissions."));
    return result;
}

static int run_host(Job *j, const TCHAR *file, int js, char **out)
{
    TCHAR exe[MAX_PATH], command[2 * MAX_PATH + 80];
    if (!system_exe(exe, _T("cscript.exe")))
        return answer(out, 0, L10N("系统目录缺少 Windows Script Host。", "Windows Script Host is missing."));
    lstrcpy(command, _T("\"")); lstrcat(command, exe);
    lstrcat(command, _T("\" //nologo //B //U //T:16 //E:"));
    lstrcat(command, js ? _T("JScript \"") : _T("VBScript \""));
    lstrcat(command, file); lstrcat(command, _T("\""));
    return run_child(j,exe,command,j->root,1,out);
}

int source_preview_ok(const WCHAR *p)
{
    if(!p) return 0;
    for(;*p;++p)
        if ((*p < 32 && *p != '\t' && *p != '\n' && *p != '\r') ||
            (*p >= 0x200b && *p <= 0x200f) || (*p >= 0x2028 && *p <= 0x202e) ||
            (*p >= 0x2060 && *p <= 0x206f) || *p == 0xfeff) return 0;
    return 1;
}

static int script(Job *j, const char *path, char **out)
{
    TCHAR full[MAX_PATH], copy[MAX_PATH];
    const char *ext = path ? strrchr(path, '.') : NULL;
    int js = ext && !lstrcmpiA(ext, ".js"), result;
    char *text = NULL, *label, *root, *preview;
    WCHAR *wide;
    HANDLE lock;
    if (!js && (!ext || lstrcmpiA(ext, ".vbs")))
        return answer(out, 0, L10N("仅支持工作区内的 .js 和 .vbs 文件。", "Only workspace .js and .vbs files are supported."));
    if (j->mode == 0 && !permit(j, L10N("预览脚本", "Preview script"),
        join(L10N("先读取工作区内的文件以显示完整脚本。运行前会再次确认。\r\n",
                  "Read this workspace file to preview the full script. You will be asked again before it runs.\r\n"),
             path, NULL)))
        return answer(out, -1, L10N("已取消预览。", "Preview canceled."));
    result = read_local(j, path, full, &text);
    if (result != 1) { *out = text; return result; }
    wide = from_utf8(text);
    if (!wide) { free(text); return answer(out, 0, L10N("脚本编码错误。", "Invalid script encoding.")); }
    if (!source_preview_ok(wide)) {
        free(wide); free(text);
        return answer(out, 0, L10N("脚本含有无法可靠预览的控制字符。",
                                    "Control characters prevent an accurate script preview."));
    }
    label = to_utf8(full); root = to_utf8(j->root);
    preview = label && root ? join(
        L10N("脚本拥有当前用户权限，可修改工作区外文件、联网和启动程序。"
             "仅在理解全部代码时允许。运行以下内容的临时副本，限时 15 秒。停止宿主不撤销操作，也不保证停止子进程。"
             "\r\n源文件\r\n",
             "This script runs as you. It can change files outside the workspace, access the network and start programs. "
             "Approve only if you understand all the code. A temporary copy runs for up to 15 seconds. "
             "Stopping the host cannot undo changes and may leave child processes running.\r\nSource file\r\n"),
        label, L10N("\r\n工作目录\r\n", "\r\nWorking folder\r\n"), root, "\r\n\r\n", text, NULL) : NULL;
    free(text); free(root); free(label);
    if (!permit(j, L10N("高风险操作 · 运行脚本", "High risk - Run script"), preview)) {
        free(wide); return answer(out, -1, L10N("已取消运行。", "Script canceled."));
    }
    lock = snapshot(copy, wide, js);
    free(wide);
    if (lock == INVALID_HANDLE_VALUE)
        return answer(out, 0, L10N("无法创建并锁定脚本副本。", "Cannot create and lock a script copy."));
    result = run_host(j, copy, js, out);
    CloseHandle(lock);
    if (!DeleteFile(copy)) {
        char *warning = join(*out ? *out : "", L10N("\r\n临时脚本未能清理，请检查临时目录。",
            "\r\nCould not remove the temporary script. Check your temp folder."), NULL);
        if (warning) { free(*out); *out = warning; }
    }
    return result;
}

int desktop_tool(Job *j, const char *name, const char *app, const char *path, const char *text, char **out)
{
    *out = NULL;
    if (stopped(j)) return answer(out, -1, L10N("已取消操作。", "Canceled."));
    if (name && !strcmp(name, "launch_app")) return launch(j, app, path, out);
    if (name && !strcmp(name, "insert_text")) return insert(j, text, out);
    if (name && !strcmp(name, "run_script")) return script(j, path, out);
    return answer(out, 0, L10N("未知的桌面操作。", "Unknown desktop action."));
}
