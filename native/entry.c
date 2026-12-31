#include "seed.h"
void __cdecl __security_init_cookie(void);
int load_han(void);
void free_han(void);
extern int han_mode;

/* Prefer the platform's own font selection and skip all decompression on
   machines with an installed Chinese font. */
static int has_chinese_font(void)
{
    static const TCHAR *names[] = {
        TEXT("\\Fonts\\simsun.ttc"), TEXT("\\Fonts\\simsun.ttf"),
        TEXT("\\Fonts\\msyh.ttc"), TEXT("\\Fonts\\msyh.ttf"),
        TEXT("\\Fonts\\mingliu.ttc"), TEXT("\\Fonts\\simhei.ttf")
    };
    TCHAR file[MAX_PATH];
    UINT i, len = GetWindowsDirectory(file, MAX_PATH);
    if (!len || len > MAX_PATH - 24) return 0;
    for (i = 0; i < sizeof(names)/sizeof(names[0]); ++i) {
        DWORD attr;
        lstrcpy(file+len, names[i]);
        attr = GetFileAttributes(file);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) return 1;
    }
    return 0;
}
static int choose_font(void)
{
#ifndef UNICODE
    /* An ANSI control cannot display bytes outside its system code page. */
    if (GetACP() != 936) return -1;
#endif
    if (has_chinese_font()) return 2;
    return load_han() ? 1 : -1;
}

void __cdecl seed_entry(void) {
    int lang, rc;
    __security_init_cookie();
    lang=saved_language();
    han_mode=choose_font();
    use_english = lang==2 || han_mode<0;
    rc=ui_main(GetModuleHandle(NULL));
    free_han();
    ExitProcess((UINT)rc);
}
