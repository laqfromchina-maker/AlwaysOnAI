#include "seed.h"

/* System message boxes cannot use the process-private Han font. */
typedef struct { UINT kind; const TCHAR *message; } Note;
static INT_PTR CALLBACK note_proc(HWND w,UINT msg,WPARAM wp,LPARAM lp)
{
    if (msg==WM_INITDIALOG) {
        Note *note=(Note *)lp;
        local_font(w);
        SetDlgItemText(w,85,note->message);
        if (note->kind==MB_OK) {
            ShowWindow(GetDlgItem(w,IDYES),SW_HIDE);
            ShowWindow(GetDlgItem(w,IDNO),SW_HIDE);
            SetDlgItemText(w,IDCANCEL,TEXT("确定"));
        } else if (note->kind==MB_YESNO) {
            ShowWindow(GetDlgItem(w,IDCANCEL),SW_HIDE);
            SendMessage(w,DM_SETDEFID,IDNO,0);
            SetFocus(GetDlgItem(w,IDNO));
            return FALSE;
        }
        SetFocus(GetDlgItem(w,IDCANCEL));
        return FALSE;
    }
    if (msg==WM_CLOSE) { EndDialog(w,IDCANCEL); return TRUE; }
    if (msg==WM_COMMAND && (wp==IDYES || wp==IDNO || wp==IDCANCEL)) {
        EndDialog(w,wp); return TRUE;
    }
    return FALSE;
}

int seed_message(HWND w,const TCHAR *message,const TCHAR *caption,UINT flags)
{
    Note note;
    if (han_mode!=1 || use_english) return MessageBox(w,message,caption,flags);
    note.kind=flags&MB_TYPEMASK;
    note.message=message;
    return (int)DialogBoxParam(GetModuleHandle(NULL),MAKEINTRESOURCE(111),w,note_proc,(LPARAM)&note);
}
