#include "seed.h"
#include "miniz.h"

/* These entry points are absent on Win9x. Resolve both from the already
   loaded system GDI module before allocating or registering a font. */
typedef HANDLE (WINAPI *AddMemoryFont)(PVOID, DWORD, PVOID, DWORD *);
typedef BOOL (WINAPI *RemoveMemoryFont)(HANDLE);
typedef DWORD (WINAPI *GlyphIndices)(HDC, LPCWSTR, int, LPWORD, DWORD);
static RemoveMemoryFont remove_font;
static GlyphIndices glyphs;
static HANDLE resource;
static HFONT font;
int han_mode; /* 0 test process, 1 private font, 2 installed, -1 unavailable */

void free_han(void)
{
    if (font) DeleteObject(font);
    if (resource && remove_font) remove_font(resource);
    font = NULL;
    resource = NULL;
    remove_font = NULL;
    glyphs = NULL;
    if (han_mode == 1) han_mode = -1;
}

/* CreateFont can succeed by substituting a different family. Confirm the
   mapped face before choosing the Chinese dialog templates. */
static HFONT select_han(HDC dc, DWORD charset)
{
    char name[LF_FACESIZE];
    HGDIOBJ previous;
    int matched;
    HFONT candidate = CreateFontA(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        charset, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, "AOA Han");
    if (!candidate) return NULL;
    previous = SelectObject(dc, candidate);
    matched = previous && GetTextFaceA(dc, LF_FACESIZE, name) > 0 && !lstrcmpiA(name, "AOA Han");
    if (previous) SelectObject(dc, previous);
    if (matched) return candidate;
    DeleteObject(candidate);
    return NULL;
}

int load_han(void)
{
    union { FARPROC proc; AddMemoryFont call; } add;
    union { FARPROC proc; RemoveMemoryFont call; } remove;
    union { FARPROC proc; GlyphIndices call; } indices;
    HMODULE gdi;
    HRSRC res;
    HGLOBAL memory;
    const BYTE *packed;
    BYTE *raw;
    DWORD bytes, length, count = 0;
    HDC dc;
    if (font) return 1;
    gdi = GetModuleHandle(TEXT("gdi32.dll"));
    if (!gdi) return 0;
    add.proc = GetProcAddress(gdi, "AddFontMemResourceEx");
    remove.proc = GetProcAddress(gdi, "RemoveFontMemResourceEx");
    indices.proc = GetProcAddress(gdi, "GetGlyphIndicesW");
    if (!add.proc || !remove.proc) return 0;
    res = FindResourceA(NULL, MAKEINTRESOURCEA(408), MAKEINTRESOURCEA(10));
    if (!res || (bytes = SizeofResource(NULL, res)) <= 4) return 0;
    memory = LoadResource(NULL, res);
    if (!memory || !(packed = LockResource(memory))) return 0;
    memcpy(&length, packed, sizeof(length));
    if (length < 12 || length > 8u*1024*1024 || !(raw = malloc(length))) return 0;
    if (tinfl_decompress_mem_to_mem(raw, length, packed+4, bytes-4, 0) == length) {
        remove_font = remove.call;
        resource = add.call(raw, length, NULL, &count);
    }
    /* GDI owns its private copy until all dialogs have closed. */
    free(raw);
    if (resource && count && (dc = CreateCompatibleDC(NULL)) != NULL) {
        font = select_han(dc, DEFAULT_CHARSET);
        if (!font) font = select_han(dc, GB2312_CHARSET);
        DeleteDC(dc);
    }
    if (!font) free_han();
    else {
        han_mode = 1;
        glyphs = indices.call;
    }
    return font != NULL;
}

/* Do not approve text shown as missing glyphs. Check the selected private
   face, not the system font mapper. Bound the working set for large previews. */
int han_supported(const WCHAR *w)
{
    WCHAR text[96];
    WORD ids[96];
    HDC dc;
    HGDIOBJ old;
    int ok = 0;
    if (!w || !font || !glyphs) return 0;
    dc = CreateCompatibleDC(NULL);
    if (!dc) return 0;
    old = SelectObject(dc, font);
    if (!old) goto done;
    while (*w) {
        int i, n = 0;
        while (*w && n < 96) {
            WCHAR c = *w++;
            if (c == '\r' || c == '\n' || c == '\t') continue;
            if (c < 32 || (c >= 0xd800 && c <= 0xdfff)) goto done;
            text[n++] = c;
        }
        if (!n) continue;
        if (glyphs(dc, text, n, ids, GGI_MARK_NONEXISTING_GLYPHS) != (DWORD)n) goto done;
        for (i = 0; i < n; ++i) if (!ids[i] || ids[i] == 0xffff) goto done;
    }
    ok = 1;
done:
    if (old) SelectObject(dc, old);
    DeleteDC(dc);
    return ok;
}

static BOOL CALLBACK apply_han(HWND w, LPARAM value)
{
    SendMessage(w, WM_SETFONT, (WPARAM)value, FALSE);
    return TRUE;
}

void local_font(HWND w)
{
    if (!font || !w) return;
    /* The system draws captions using a font outside WM_SETFONT. */
    SetWindowText(w, TEXT("AlwaysOn AI"));
    apply_han(w, (LPARAM)font);
    EnumChildWindows(w, apply_han, (LPARAM)font);
}
