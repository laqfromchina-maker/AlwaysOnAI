#include "seed.h"

static const TCHAR app_key[] = TEXT("Software\\AlwaysOnAI");
static const TCHAR startup_key[] = TEXT("Software\\Microsoft\\Windows\\CurrentVersion\\Run");
static const TCHAR startup_name[] = TEXT("AlwaysOnAI");
enum { MODEL_BUTTON = 70, RULES_BUTTON, LANG_BOX, START_BOX, FOLDER_BOX, CHANGE_DIR,
       DEFAULT_DIR, BACKUP_CHATS, RESTORE_CHATS, IMPORT_CHATS, START_NOTE };

int saved_language(void)
{
    DWORD value = 0, type = 0, size = sizeof(value);
    HKEY key;
    if (RegOpenKeyEx(HKEY_CURRENT_USER, app_key, 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        if (RegQueryValueEx(key, TEXT("Language"), NULL, &type, (BYTE *)&value, &size) != ERROR_SUCCESS ||
            type != REG_DWORD || size != sizeof(value) || value > 2) value = 0;
        RegCloseKey(key);
    }
    return (int)value;
}

static int save_language(DWORD value)
{
    HKEY key;
    LONG result;
    if (value > 2 || RegCreateKeyEx(HKEY_CURRENT_USER, app_key, 0, NULL, REG_OPTION_NON_VOLATILE,
                                   KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS) return 0;
    result = RegSetValueEx(key, TEXT("Language"), 0, REG_DWORD, (const BYTE *)&value, sizeof(value));
    RegCloseKey(key);
    return result == ERROR_SUCCESS && saved_language() == (int)value;
}

/* Startup is opt-in and contains only the quoted path of the running EXE. */
static int startup_command(TCHAR *command)
{
    TCHAR path[MAX_PATH], *p, *last;
    DWORD attr, n = GetModuleFileName(NULL, path, MAX_PATH);
    if (n < 8 || n > MAX_PATH - 3 || path[1] != TEXT(':') || path[2] != TEXT('\\') ||
        lstrcmpi(path + n - 4, TEXT(".exe"))) return 0;
    last = path + 2;
    for (p = path + 3; *p; p = CharNext(p)) {
        if (*p == TEXT('"') || *p == TEXT(':') || (unsigned short)*p < 32) return 0;
        if (*p == TEXT('\\')) last = p;
    }
    lstrcpy(command, TEXT("\""));
    lstrcat(command, path);
    lstrcat(command, TEXT("\""));
    last[last == path + 2 ? 1 : 0] = 0;
    if (!valid_root(path)) return 0;
    command[n + 1] = 0;
    attr = GetFileAttributes(command + 1);
    command[n + 1] = TEXT('"');
    return attr != INVALID_FILE_ATTRIBUTES &&
           !(attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT));
}

/* -1 means unreadable or owned by another copy. Never claim or delete it. */
static int startup_value(HKEY key, const TCHAR *command)
{
    TCHAR value[MAX_PATH];
    DWORD type = 0, size = sizeof(value);
    LONG rc = RegQueryValueEx(key, startup_name, NULL, &type, (BYTE *)value, &size);
    if (rc == ERROR_FILE_NOT_FOUND) return 0;
    if (rc != ERROR_SUCCESS || type != REG_SZ ||
        size != (lstrlen(command) + 1) * sizeof(TCHAR) || value[lstrlen(command)] ||
        lstrcmpi(value, command)) return -1;
    return 1;
}

static int startup_status(void)
{
    TCHAR command[MAX_PATH];
    HKEY key;
    LONG rc;
    int state;
    if (!startup_command(command)) return -1;
    rc = RegOpenKeyEx(HKEY_CURRENT_USER, startup_key, 0, KEY_QUERY_VALUE, &key);
    if (rc != ERROR_SUCCESS) return rc == ERROR_FILE_NOT_FOUND ? 0 : -1;
    state = startup_value(key, command);
    RegCloseKey(key);
    return state;
}

/* Called only by Save after a checkbox change. Check ownership again on
   the write handle so a stale dialog never replaces an unrelated entry. */
static int set_startup(int enabled)
{
    TCHAR command[MAX_PATH];
    HKEY key;
    LONG rc;
    int state, ok;
    if (!startup_command(command)) return 0;
    if (enabled)
        rc = RegCreateKeyEx(HKEY_CURRENT_USER, startup_key, 0, NULL, REG_OPTION_NON_VOLATILE,
                            KEY_QUERY_VALUE | KEY_SET_VALUE, NULL, &key, NULL);
    else
        rc = RegOpenKeyEx(HKEY_CURRENT_USER, startup_key, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key);
    if (rc != ERROR_SUCCESS) return !enabled && rc == ERROR_FILE_NOT_FOUND;
    state = startup_value(key, command);
    if (state == 0 && enabled)
        rc = RegSetValueEx(key, startup_name, 0, REG_SZ, (const BYTE *)command,
                           (lstrlen(command) + 1) * sizeof(TCHAR));
    else if (state == 1 && !enabled) rc = RegDeleteValue(key, startup_name);
    ok = state >= 0 && rc == ERROR_SUCCESS && startup_value(key, command) == enabled;
    RegCloseKey(key);
    return ok;
}

static int message(HWND owner, const char *text, UINT flags)
{
    TCHAR *s = to_transcript(text);
    int answer = s ? seed_message(owner, s, TEXT("AlwaysOn AI"), flags) : IDCANCEL;
    free(s);
    return answer;
}

static void refresh_folder(HWND w)
{
    TCHAR path[MAX_PATH], *error;
    if (chat_storage(path)) SetDlgItemText(w, FOLDER_BOX, path);
    else {
        error = to_transcript(L10N("对话目录不可用，请更改目录。", "Chat folder unavailable. Choose another folder."));
        SetDlgItemText(w, FOLDER_BOX, error ? error : TEXT(""));
        free(error);
    }
}

static int language_item(HWND w, const char *text, int expected)
{
    TCHAR *s = to_native(text);
    int ok = s && SendDlgItemMessage(w, LANG_BOX, CB_ADDSTRING, 0, (LPARAM)s) == expected;
    free(s);
    return ok;
}

static INT_PTR CALLBACK preferences_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    static int language, startup;
    int id = LOWORD(wp), choice, enabled;
    (void)lp;
    if (msg == WM_INITDIALOG) {
        local_font(w);
        language = saved_language();
        startup = startup_status();
        if (!language_item(w, L10N("自动", "Automatic"), 0) ||
            !language_item(w, L10N("简体中文", "Simplified Chinese"), 1) ||
            !language_item(w, "English", 2) ||
            SendDlgItemMessage(w, LANG_BOX, CB_SETCURSEL, language, 0) != language) {
            EndDialog(w, -1); return TRUE;
        }
        CheckDlgButton(w, START_BOX, startup > 0 ? BST_CHECKED : BST_UNCHECKED);
        if (startup < 0) {
            TCHAR *s = to_transcript(L10N("无法核实程序路径或已有启动项，已停用此选项。",
                                           "Cannot verify this program or the existing startup entry."));
            EnableWindow(GetDlgItem(w, START_BOX), FALSE);
            if (s) SetDlgItemText(w, START_NOTE, s);
            free(s);
        }
        refresh_folder(w);
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && id == IDCANCEL)) {
        EndDialog(w, IDCANCEL); return TRUE;
    }
    if (msg != WM_COMMAND || HIWORD(wp) != BN_CLICKED) return FALSE;
    if (id == RULES_BUTTON) { edit_instructions(w); return TRUE; }
    if (id >= CHANGE_DIR && id <= IMPORT_CHATS) {
        storage_action(w, id - CHANGE_DIR + 1);
        refresh_folder(w);
        return TRUE;
    }
    if (id != IDOK && id != MODEL_BUTTON) return FALSE;
    choice = (int)SendDlgItemMessage(w, LANG_BOX, CB_GETCURSEL, 0, 0);
    enabled = IsDlgButtonChecked(w, START_BOX) == BST_CHECKED;
    if (id == MODEL_BUTTON) {
        if ((choice != language || (startup >= 0 && enabled != startup)) &&
            message(w, L10N("放弃未保存的语言和启动设置，前往模型设置吗？",
                            "Discard unsaved language and startup changes and open model settings?"),
                    MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES) return TRUE;
        EndDialog(w, MODEL_BUTTON); return TRUE;
    }
    if (choice != language) {
        if (!save_language((DWORD)choice)) {
            message(w, L10N("无法保存语言设置，请检查当前账户的注册表权限。",
                            "Cannot save the language. Check registry access for this account."), MB_ICONWARNING | MB_OK);
            return TRUE;
        }
        language = choice;
    }
    if (startup >= 0 && enabled != startup && !set_startup(enabled)) {
        message(w, L10N("无法保存启动设置，请检查程序路径、已有启动项和当前账户的注册表权限。",
                        "Cannot save startup settings. Check the program path, existing entry and registry access."),
                MB_ICONWARNING | MB_OK);
        return TRUE;
    }
    EndDialog(w, IDOK);
    return TRUE;
}

int preferences(HWND owner)
{
    INT_PTR result = DialogBox(GetModuleHandle(NULL), MAKEINTRESOURCE(use_english ? 209 : 109),
                               owner, preferences_proc);
    if (result == -1)
        message(owner, L10N("无法打开设置窗口。", "Could not open Settings."), MB_ICONWARNING | MB_OK);
    return result == MODEL_BUTTON;
}
