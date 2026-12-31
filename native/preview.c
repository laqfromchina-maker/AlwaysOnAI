#include "seed.h"
#include <commdlg.h>
#include <stddef.h>

#define ROWS 9
#define COLS 4
#define MAX_TEXT (24u * 1024)
#define READONLY (WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL)
enum { STATUS = 51, PREV_PAGE, NEXT_PAGE, LEFT_COL, RIGHT_COL, SELECT_ALL,
       TITLE_BOX, BODY_BOX, COL_LABEL = 60, ROW_LABEL = 70, CELL = 80,
       SAVE_SHEET = 120, EDIT_COPY = 121 };
typedef struct {
    TCHAR path[MAX_PATH];
    char *text, **parts, *source, *markup;
    int kind, count, cols, top, left, html, dirty, loading;
    BYTE touched[ROWS * COLS];
} View;

/* Only one modal viewer is active on the UI thread. */
static View *view;

static int put(HWND w, int id, const char *text)
{
    TCHAR *s = to_transcript(text);
    int ok = s && SetDlgItemText(w, id, s);
    free(s);
    return ok;
}

static int control(HWND w, int id, LPCTSTR cls, DWORD style, int x, int y, int dx, int dy)
{
    RECT box;
    HWND h;
    box.left = x; box.top = y; box.right = x + dx; box.bottom = y + dy;
    MapDialogRect(w, &box);
    h = CreateWindowEx(!lstrcmp(cls, TEXT("EDIT")) ? WS_EX_CLIENTEDGE : 0,
        cls, TEXT(""), style | WS_CHILD | WS_VISIBLE, box.left, box.top,
        box.right - box.left, box.bottom - box.top, w, (HMENU)(INT_PTR)id,
        GetModuleHandle(NULL), NULL);
    if (h) SendMessage(h, WM_SETFONT, SendDlgItemMessage(w, 50, WM_GETFONT, 0, 0), TRUE);
    return h != NULL;
}

static int button(HWND w, int id, int x, const char *label)
{
    int width = id == SAVE_SHEET ? 67 : view->kind == 1 ? 48 : 64;
    return control(w, id, TEXT("BUTTON"), WS_TABSTOP, x, 204, width, 16) && put(w, id, label);
}

static int controls(HWND w)
{
    int i, j;
    if (!SetDlgItemText(w, 50, view->path)) return 0;
    if (view->kind == 1) {
        for (j = 0; j < COLS; ++j)
            if (!control(w, COL_LABEL + j, TEXT("STATIC"), SS_CENTER, 32 + j*76, 22, 76, 10)) return 0;
        for (i = 0; i < ROWS; ++i) {
            if (!control(w, ROW_LABEL + i, TEXT("STATIC"), SS_RIGHT, 5, 36 + i*16, 24, 11)) return 0;
            for (j = 0; j < COLS; ++j)
                if (!control(w, CELL + i*COLS + j, TEXT("EDIT"), WS_TABSTOP | ES_AUTOHSCROLL,
                             32 + j*76, 32 + i*16, 76, 16)) return 0;
        }
        if (!button(w, LEFT_COL, 110, L10N("向左(&L)", "&Left")) ||
            !button(w, RIGHT_COL, 162, L10N("向右(&R)", "&Right")) ||
            !button(w, SAVE_SHEET, 216, L10N("另存副本(&S)", "&Save a copy")) ||
            !put(w, 59, L10N("直接编辑单元格。另存只保留首表数据，不保留公式和复杂格式。",
                              "Edit cells directly. Copy keeps first sheet values only, no formulas or rich formatting."))) return 0;
    } else {
        int top = view->kind == 2 ? 43 : 24;
        if (view->kind == 2 && !control(w, TITLE_BOX, TEXT("EDIT"), READONLY, 6, 24, 330, 15)) return 0;
        if (!control(w, BODY_BOX, TEXT("EDIT"), WS_TABSTOP | ES_MULTILINE | ES_READONLY |
                     WS_VSCROLL | ES_AUTOVSCROLL, 6, top, 330, 174 - top)) return 0;
        SendDlgItemMessage(w, BODY_BOX, EM_SETLIMITTEXT, 120000, 0);
        if (!button(w, SELECT_ALL, view->kind == 2 ? 144 : 6,
                    view->kind == 2 ? L10N("选中正文(&A)", "Select &body") :
                                 L10N("全选(&A)", "Select &all"))) return 0;
        if (!button(w, EDIT_COPY, view->kind == 2 ? 213 : 75,
                    view->html ? L10N("编辑源码(&E)", "&Edit source") : L10N("编辑(&E)", "&Edit")) ||
            !put(w, 59, L10N("可编辑后另存为新文件，原件不变。", "Edit and save a new file. The original stays intact."))) return 0;
    }
    return (view->kind != 2 && view->kind != 1) ||
           (button(w, PREV_PAGE, 6, L10N("上一页(&P)", "&Previous")) &&
            button(w, NEXT_PAGE, view->kind == 1 ? 58 : 75, L10N("下一页(&N)", "&Next")));
}

static int normalize(char *text)
{
    char *p = text, *q = text;
    int n = 1;
    while (*p) {
        if (*p == '\r') {
            if (p[1] == '\n') ++p;
            *q++ = '\n'; ++p; ++n;
        } else {
            if (*p == '\n') ++n;
            *q++ = *p++;
        }
    }
    *q = 0;
    return n;
}

/* Split on UTF-8 byte delimiters before converting to ANSI or Unicode. */
static int index_text(View *v)
{
    char *p = v->text, *line = p, *start = p;
    int n = normalize(p), cols = 1;
    if (v->kind != 1 && v->kind != 2) return 1;
    v->parts = calloc(n + 1, sizeof(char *));
    if (!v->parts) return 0;
    if (v->kind == 2) {
        for (;;) {
            char *end = strchr(line, '\n');
            size_t len = end ? (size_t)(end - line) : strlen(line);
            if (len == 3 && !memcmp(line, "---", 3)) {
                if (line > start) { line[-1] = 0; v->parts[v->count++] = start; }
                if (!end) break;
                start = end + 1;
            } else if (!end) {
                if (line > start || *line) v->parts[v->count++] = start;
                break;
            }
            line = end + 1;
        }
        if (!v->count) { *p = 0; v->parts[v->count++] = p; }
        return 1;
    }
    v->parts[v->count++] = p;
    for (;; ++p) {
        if (*p == '\t') ++cols;
        if (*p && *p != '\n') continue;
        if (cols > v->cols) v->cols = cols;
        cols = 1;
        if (!*p) break;
        *p = 0;
        v->parts[v->count++] = p + 1;
    }
    return 1;
}

static void column(char *s, int n)
{
    char rev[8];
    int k = 0;
    while (n) { --n; rev[k++] = (char)('A' + n % 26); n /= 26; }
    while (k) *s++ = rev[--k];
    *s = 0;
}

static int table(HWND w)
{
    char label[128], a[8], b[8], *p, *q;
    int i, j, ok, last = min(view->left + COLS, view->cols);
    for (j = 0; j < COLS; ++j) {
        column(label, view->left + j < last ? view->left + j + 1 : 0);
        if (!put(w, COL_LABEL + j, label)) return 0;
    }
    for (i = 0; i < ROWS; ++i) {
        int row = view->top + i;
        p = row < view->count ? view->parts[row] : NULL;
        if (p) wsprintfA(label, "%d", row + 1); else label[0] = 0;
        if (!put(w, ROW_LABEL + i, label)) return 0;
        for (j = 0; p && j < view->left; ++j) {
            p = strchr(p, '\t');
            if (p) ++p;
        }
        for (j = 0; j < COLS; ++j) {
            q = p ? strchr(p, '\t') : NULL;
            if (q) *q = 0;
            ok = put(w, CELL + i*COLS + j, p ? p : "");
            EnableWindow(GetDlgItem(w, CELL + i*COLS + j), row < view->count && view->left + j < last);
            if (q) *q++ = '\t';
            if (!ok) return 0;
            p = q;
        }
    }
    column(a, view->left + 1); column(b, last);
    wsprintfA(label, L10N("第 %d-%d 行，共 %d 行     第 %s-%s 列，共 %d 列",
                          "Rows %d-%d of %d      Columns %s-%s of %d"),
              view->top + 1, min(view->top + ROWS, view->count), view->count, a, b, view->cols);
    EnableWindow(GetDlgItem(w, LEFT_COL), view->left > 0);
    EnableWindow(GetDlgItem(w, RIGHT_COL), last < view->cols);
    return put(w, STATUS, label);
}

static int display(HWND w)
{
    char label[96], *text = view->text, *q, *lines;
    int ok;
    if (view->kind == 1 || view->kind == 2) {
        EnableWindow(GetDlgItem(w, PREV_PAGE), view->top > 0);
        EnableWindow(GetDlgItem(w, NEXT_PAGE), view->top + (view->kind == 1 ? ROWS : 1) < view->count);
    }
    if (view->kind == 1) {
        view->loading = 1;
        ok = table(w);
        view->loading = 0;
        return ok;
    }
    if (view->kind == 2) {
        text = view->parts[view->top];
        q = strchr(text, '\n');
        if (q) *q = 0;
        ok = put(w, TITLE_BOX, text);
        if (q) *q++ = '\n';
        if (!ok) return 0;
        text = q ? q : "";
        wsprintfA(label, L10N("幻灯片 %d / %d", "Slide %d of %d"), view->top + 1, view->count);
        if (!put(w, STATUS, label)) return 0;
    } else if (!put(w, STATUS, L10N("选中文字后，按 Ctrl+C 复制。", "Select text and press Ctrl+C to copy."))) return 0;
    lines = q = malloc(2 * strlen(text) + 1);
    if (!lines) return 0;
    while (*text) {
        if (*text == '\n') *q++ = '\r';
        *q++ = *text++;
    }
    *q = 0;
    ok = put(w, BODY_BOX, lines);
    free(lines);
    SendDlgItemMessage(w, BODY_BOX, EM_SETSEL, 0, 0);
    return ok;
}

static int notice(HWND w, const char *message, UINT flags)
{
    TCHAR *s = to_transcript(message);
    int result = s ? seed_message(w, s, TEXT("AlwaysOn AI"), flags) : IDCANCEL;
    free(s);
    return result;
}

static const TCHAR *extension(const TCHAR *path)
{
    const TCHAR *ext = NULL;
    for (; *path; path = CharNext(path)) {
        if (*path == TEXT('\\')) ext = NULL;
        if (*path == TEXT('.')) ext = path;
    }
    return ext ? ext : TEXT("");
}

static int save_copy(HWND w, const char *text)
{
    OPENFILENAME of = {0};
    TCHAR dest[MAX_PATH], *p, *name;
    const TCHAR *ext = extension(view->path);
    if (view->kind == 1) ext = TEXT(".xlsx");
    else if (!*ext || lstrlen(ext) > 10) ext = TEXT(".txt");
    lstrcpy(dest, view->path);
    name = dest;
    for (p = dest; *p; p = CharNext(p)) if (*p == TEXT('\\')) name = p + 1;
    if (name - dest + lstrlen(ext) + 5 >= MAX_PATH) return 0;
    lstrcpy(name, TEXT("copy")); lstrcat(name, ext);
    of.lStructSize = (DWORD)(offsetof(OPENFILENAME, lpTemplateName) + sizeof(of.lpTemplateName));
    of.hwndOwner = w;
    of.lpstrFile = dest;
    of.nMaxFile = MAX_PATH;
    of.nFilterIndex = 1;
    of.lpstrFilter = view->kind == 1 ? TEXT("Excel (*.xlsx)\0*.xlsx\0") :
                     view->kind == 2 ? TEXT("PowerPoint (*.pptx)\0*.pptx\0") :
                     view->kind == 3 ? TEXT("Word (*.docx)\0*.docx\0") :
                     view->html ? TEXT("HTML\0*.html;*.htm\0") : TEXT("*.*\0*.*\0");
    of.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY | OFN_NOTESTFILECREATE |
               OFN_NONETWORKBUTTON | OFN_NODEREFERENCELINKS | OFN_EXPLORER | OFN_DONTADDTORECENT;
    if (!GetSaveFileName(&of)) return 0;
    if (!*extension(dest) && lstrlen(dest) + lstrlen(ext) < MAX_PATH) lstrcat(dest, ext);
    if ((view->kind && lstrcmpi(extension(dest), ext)) ||
        (view->html && lstrcmpi(extension(dest), TEXT(".html")) && lstrcmpi(extension(dest), TEXT(".htm"))) ||
        !lstrcmpi(view->path, dest) || !save_preview_copy(dest, text, view->kind)) {
        notice(w, L10N("另存失败。请使用新文件名，检查格式、内容长度和目录权限。原件未修改。",
                         "Cannot save. Use a new file name. Check format, size and folder access. The original is unchanged."),
               MB_ICONWARNING | MB_OK);
        return 0;
    }
    lstrcpy(view->path, dest);
    view->dirty = 0;
    return 1;
}

static char *read_control(HWND w, int id)
{
    HWND edit = GetDlgItem(w, id);
    int n = GetWindowTextLength(edit);
    TCHAR *s;
    char *text = NULL;
    if (!edit || n < 0 || n > (int)(MAX_TEXT * 2)) return NULL;
    s = calloc(n + 1, sizeof(TCHAR));
    if (s && GetWindowText(edit, s, n + 1) == n) text = to_utf8(s);
    free(s);
    if (text) normalize(text);
    return text;
}

/* Merge only fields the user touched. In particular, an ANSI display
   substitution in another cell must never replace the original UTF-8. */
static char *sheet_data(HWND w)
{
    char *s = malloc(MAX_TEXT + 1), *value = NULL;
    const char *p, *q;
    size_t used = 0, len;
    int i, j, row, col, needed;
    if (!s) return NULL;
    for (i = 0; i < view->count; ++i) {
        row = i - view->top;
        needed = 0;
        if (row >= 0 && row < ROWS)
            for (j = 0; j < COLS; ++j)
                if (view->touched[row * COLS + j]) needed = view->left + j + 1;
        for (j = 0, p = view->parts[i]; p || j < needed; ++j) {
            if (used >= MAX_TEXT) goto bad;
            if (i || j) s[used++] = j ? '\t' : '\n';
            q = p ? strchr(p, '\t') : NULL;
            col = j - view->left;
            if (row >= 0 && row < ROWS && col >= 0 && col < COLS && view->touched[row * COLS + col]) {
                value = read_control(w, CELL + row * COLS + col);
                if (!value || strchr(value, '\n') || strchr(value, '\t')) goto bad;
                len = strlen(value);
            } else len = !p ? 0 : q ? (size_t)(q - p) : strlen(p);
            if (len > MAX_TEXT - used) goto bad;
            if (len) memcpy(s + used, value ? value : p, len);
            used += len;
            free(value); value = NULL;
            p = q ? q + 1 : NULL;
        }
    }
    s[used] = 0;
    return s;
bad:
    free(value); free(s);
    notice(w, L10N("表格最多 24 KiB。单元格内不能有换行或制表符。",
                   "Sheet limit is 24 KiB. Remove tabs and line breaks from cells."), MB_ICONWARNING | MB_OK);
    return NULL;
}

static int retain_page(HWND w)
{
    View next = {0};
    if (!memchr(view->touched, 1, sizeof(view->touched))) return 1;
    next.kind = 1;
    next.text = sheet_data(w);
    if (!next.text || !index_text(&next)) { free(next.text); return 0; }
    free(view->text); free(view->parts);
    view->text = next.text; view->parts = next.parts;
    view->count = next.count; view->cols = next.cols;
    memset(view->touched, 0, sizeof(view->touched));
    return 1;
}

static int finish(HWND w, int saving)
{
    char *data;
    int ok;
    if (!saving && view->dirty) {
        int choice = notice(w, L10N("编辑尚未保存。要另存为新文件吗？选择“否”将放弃修改。",
                                    "Save edits to a new file? Choose No to discard your changes."),
                            MB_ICONQUESTION | MB_YESNOCANCEL);
        if (choice != IDYES && choice != IDNO) return 0;
        saving = choice == IDYES;
    }
    if (!saving) { EndDialog(w, IDCANCEL); return 1; }
    data = view->kind == 1 ? sheet_data(w) : view->markup ? dupstr(view->markup) : read_control(w, 62);
    if (!data) return 0;
    ok = save_copy(w, data);
    free(data);
    if (ok) EndDialog(w, IDOK);
    return ok;
}

static int set_editor(HWND w, const char *text, int preview)
{
    char *s, *q, *round;
    TCHAR *native;
    int ok;
    q = s = malloc(2 * strlen(text) + 1);
    if (!s) return 0;
    for (round = (char *)text; *round; ++round) {
        if (*round == '\n') *q++ = '\r';
        *q++ = *round;
    }
    *q = 0;
    native = preview ? to_transcript(s) : to_native(s);
    free(s);
    view->loading = 1;
    ok = native && SetDlgItemText(w, 62, native);
    view->loading = 0;
    free(native);
    if (!preview && ok) {
        round = read_control(w, 62);
        ok = round && !strcmp(round, text);
        free(round);
    }
    SendDlgItemMessage(w, 62, EM_SETREADONLY, preview, 0);
    SendDlgItemMessage(w, 62, EM_SETSEL, 0, 0);
    return ok;
}

static INT_PTR CALLBACK edit_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    int id = LOWORD(wp);
    (void)lp;
    if (msg == WM_INITDIALOG) {
        local_font(w);
        const char *hint = view->kind == 2 ?
            L10N("每页第一行为标题，后续各行为正文。用单独一行 --- 分页。只另存文字，不保留原布局和图形。",
                 "Start each slide with its title. Separate slides with --- on a line by itself. The new slides keep text only.") :
            view->kind == 3 ?
            L10N("每行一个段落。另存只保留正文，不保留原文档的样式、图片或复杂排版。",
                 "One paragraph per line. The copy keeps body text only. Pictures and original formatting are omitted.") :
            view->html ?
            L10N("编辑 HTML 源码。可切换查看正文，预览不运行脚本或加载外部资源。",
                 "Edit HTML source. Text preview does not run scripts or load external resources.") :
            L10N("编辑纯文本。副本使用 UTF-8 编码。", "Edit plain text. Copies use UTF-8.");
        SendDlgItemMessage(w, 62, EM_SETLIMITTEXT, MAX_TEXT * 2 + 1, 0);
        if (!put(w, 61, hint) || !set_editor(w, view->source, 0) ||
            (view->html && (!control(w, 63, TEXT("BUTTON"), WS_TABSTOP, 6, 198, 86, 17) ||
                            !put(w, 63, L10N("预览正文(&P)", "Text &preview"))))) EndDialog(w, -1);
        return TRUE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && (id == IDOK || id == IDCANCEL))) {
        finish(w, msg == WM_COMMAND && id == IDOK);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (id == 62 && HIWORD(wp) == EN_CHANGE && !view->loading) view->dirty = 1;
    if (id == 63 && view->html && HIWORD(wp) == BN_CLICKED) {
        if (view->markup) {
            if (set_editor(w, view->markup, 0)) {
                free(view->markup); view->markup = NULL;
                put(w, 63, L10N("预览正文(&P)", "Text &preview"));
            }
        } else {
            char *raw = read_control(w, 62), *plain = raw ? web_preview(raw) : NULL;
            if (plain) normalize(plain);
            if (plain && set_editor(w, plain, 1)) {
                view->markup = raw; raw = NULL;
                put(w, 63, L10N("返回源码(&P)", "Back to &source"));
            } else notice(w, L10N("无法生成正文预览。", "Cannot generate the text preview."), MB_ICONWARNING | MB_OK);
            free(raw); free(plain);
        }
        return TRUE;
    }
    return FALSE;
}

static INT_PTR CALLBACK preview_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    int id = LOWORD(wp), step = view->kind == 1 ? ROWS : 1;
    (void)lp;
    if (msg == WM_INITDIALOG) {
        local_font(w);
        view->loading = 1;
        if (!controls(w) || !display(w)) { EndDialog(w, -1); return TRUE; }
        view->loading = 0;
        SetFocus(GetDlgItem(w, view->kind == 1 ? CELL : BODY_BOX));
        return FALSE;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && (id == IDCANCEL || id == IDOK))) {
        finish(w, 0); return TRUE;
    }
    if (msg == WM_COMMAND && HIWORD(wp) == EN_CHANGE && id >= CELL && id < CELL + ROWS*COLS && !view->loading) {
        view->touched[id - CELL] = 1; view->dirty = 1;
        return TRUE;
    }
    if (msg != WM_COMMAND || HIWORD(wp) != BN_CLICKED) return FALSE;
    if (id == SAVE_SHEET && view->kind == 1) { finish(w, 1); return TRUE; }
    if (id == EDIT_COPY && view->kind != 1) {
        INT_PTR r = DialogBox(GetModuleHandle(NULL), MAKEINTRESOURCE(use_english ? 208 : 108), w, edit_proc);
        free(view->markup); view->markup = NULL; view->dirty = 0;
        if (r == IDOK) EndDialog(w, IDOK);
        else if (r == -1) notice(w, L10N("无法完整显示原文，未进入编辑。", "Cannot display the full source for editing."), MB_ICONWARNING | MB_OK);
        return TRUE;
    }
    if (id == SELECT_ALL) {
        SetFocus(GetDlgItem(w, BODY_BOX));
        SendDlgItemMessage(w, BODY_BOX, EM_SETSEL, 0, -1);
        return TRUE;
    }
    if (view->kind == 1 && !retain_page(w)) return TRUE;
    if (id == PREV_PAGE && view->top >= step) view->top -= step;
    else if (id == NEXT_PAGE && view->top + step < view->count) view->top += step;
    else if (id == LEFT_COL && view->left >= COLS) view->left -= COLS;
    else if (id == RIGHT_COL && view->left + COLS < view->cols) view->left += COLS;
    else return FALSE;
    if (!display(w)) EndDialog(w, -1);
    else if (!IsWindowEnabled(GetDlgItem(w, id)))
        SetFocus(GetDlgItem(w, id == NEXT_PAGE ? PREV_PAGE : id == PREV_PAGE ? NEXT_PAGE :
                               id == LEFT_COL ? RIGHT_COL : LEFT_COL));
    return TRUE;
}

void preview_file(HWND owner)
{
    OPENFILENAME dialog = {0};
    TCHAR path[MAX_PATH] = {0}, drive[4];
    UINT type;
    INT_PTR result = -1;
    if (view) return;
    /* Use the pre-Windows 2000 structure size on both targets. */
    dialog.lStructSize = (DWORD)(offsetof(OPENFILENAME, lpTemplateName) + sizeof(dialog.lpTemplateName));
    dialog.hwndOwner = owner;
    dialog.lpstrFile = path;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrFilter = TEXT("DOCX, XLSX, PPTX, HTML, TXT, TSV, MD, C\0*.docx;*.xlsx;*.pptx;*.htm;*.html;*.txt;*.tsv;*.md;*.c;*.h;*.js;*.vbs;*.csv;*.json;*.xml;*.css;*.log;*.py;*.ini;*.cmd;*.bat;*.svg;*.sql\0*.*\0*.*\0");
    dialog.nFilterIndex = 1;
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY |
                   OFN_NONETWORKBUTTON | OFN_NODEREFERENCELINKS | OFN_EXPLORER | OFN_DONTADDTORECENT;
    if (!GetOpenFileName(&dialog)) return;
    do {
        View v = {0};
        const TCHAR *ext = extension(path);
        result = -1;
        if (path[1] != ':' || path[2] != '\\') break;
        lstrcpyn(drive, path, 4);
        type = GetDriveType(drive);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK && type != DRIVE_CDROM) break;
        lstrcpy(v.path, path);
        v.html = !lstrcmpi(ext, TEXT(".html")) || !lstrcmpi(ext, TEXT(".htm"));
        if (v.html) {
            v.source = local_source(path);
            if (v.source) {
                v.text = web_preview(v.source);
                if (!v.text) v.text = dupstr(L10N("无法预览正文。可编辑源码。", "No text preview. You can edit the source."));
            }
        } else {
            v.text = local_preview(v.path, &v.kind);
            if (!lstrcmpi(ext, TEXT(".docx"))) v.kind = 3;
            if (v.kind != 1) v.source = dupstr(v.text);
        }
        if (v.source) normalize(v.source);
        if (v.text && (v.source || v.kind == 1) && index_text(&v)) {
            view = &v;
            result = DialogBoxParam(GetModuleHandle(NULL), MAKEINTRESOURCE(use_english ? 205 : 105),
                                    owner, preview_proc, 0);
            view = NULL;
            if (result == IDOK) lstrcpy(path, v.path);
        }
        free(v.source); free(v.parts); free(v.text);
    } while (result == IDOK);
    if (result == -1) notice(owner, L10N("无法预览。请检查本地文件的格式、大小和读权限。",
                                         "Cannot preview this local file. Check its format, size and read access."),
                             MB_ICONWARNING | MB_OK);
}
