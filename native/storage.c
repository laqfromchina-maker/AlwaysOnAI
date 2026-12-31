#include "seed.h"
#include <shlobj.h>
#include <wincrypt.h>
#include "mbedtls/base64.h"
#include "mbedtls/gcm.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/sha256.h"

/* The modal storage dialog owns a single temporary worker. No other chat
   operation runs until it exits. No application-wide password is retained. */
int copy_encrypted_chats(const TCHAR *source, int *added, int exporting);
static TCHAR test_root[MAX_PATH], target[MAX_PATH];
static const TCHAR settings[] = TEXT("Software\\AlwaysOnAI");
static const TCHAR location[] = TEXT("ChatFolder");
static int portable_mode;
static unsigned char backup_key[32];
enum { EXPORTING = 3, IMPORTING = 4, MIGRATING = 5 };

void chat_test_dir(const TCHAR *root)
{
    lstrcpyn(test_root, root ? root : TEXT(""), MAX_PATH);
}

static int slash(TCHAR *folder)
{
    int n = lstrlen(folder);
    if (n < 3 || n > MAX_PATH-16 || !valid_root(folder)) return 0;
    if (*CharPrev(folder,folder+n)!=TEXT('\\')) lstrcat(folder,TEXT("\\"));
    return 1;
}

static int subdir(TCHAR *folder, const TCHAR *name)
{
    if (!slash(folder)) return 0;
    lstrcat(folder,name);
    return (CreateDirectory(folder,NULL) || GetLastError()==ERROR_ALREADY_EXISTS) && slash(folder);
}

static int usual(TCHAR *out, int old)
{
    LPITEMIDLIST pidl = NULL;
    DWORD n = 0;
    int ok;
    if (*test_root) lstrcpy(out,test_root);
    else {
        n=GetEnvironmentVariable(old ? TEXT("APPDATA") : TEXT("ALWAYSONAI_HOME"),out,MAX_PATH);
        if (n >= MAX_PATH) return 0;
        if (!n) {
            if (FAILED(SHGetSpecialFolderLocation(NULL,old ? CSIDL_APPDATA :
                       (CSIDL_PERSONAL|CSIDL_FLAG_CREATE),&pidl)) || !pidl) return 0;
            ok=SHGetPathFromIDList(pidl,out);
            CoTaskMemFree(pidl);
            if (!ok) return 0;
        }
    }
    if (old) {
        if (!slash(out) || lstrlen(out)>MAX_PATH-35) return 0;
        lstrcat(out,TEXT("AlwaysOnAI\\Chats"));
        return slash(out);
    }
    return subdir(out,TEXT("AlwaysOnAI")) && subdir(out,TEXT("Chats"));
}

int chat_storage(TCHAR out[MAX_PATH])
{
    HKEY reg;
    DWORD type=0, size=MAX_PATH*sizeof(TCHAR);
    LONG rc;
    TCHAR env[2];
    if (*target) { lstrcpy(out,target); return slash(out); }
    if (*test_root || GetEnvironmentVariable(TEXT("ALWAYSONAI_HOME"),env,2)) return usual(out,0);
    rc=RegOpenKeyEx(HKEY_CURRENT_USER,settings,0,KEY_QUERY_VALUE,&reg);
    if (rc==ERROR_SUCCESS) {
        rc=RegQueryValueEx(reg,location,NULL,&type,(BYTE *)out,&size);
        RegCloseKey(reg);
        if (rc==ERROR_SUCCESS)
            return type==REG_SZ && size>=sizeof(TCHAR) && size%sizeof(TCHAR)==0 &&
                   !out[size/sizeof(TCHAR)-1] && (lstrlen(out)+1)*sizeof(TCHAR)==size && slash(out);
    }
    return rc==ERROR_FILE_NOT_FOUND && usual(out,0);
}

static int save_location(const TCHAR *folder)
{
    HKEY reg;
    LONG rc;
    if (RegCreateKeyEx(HKEY_CURRENT_USER,settings,0,NULL,0,KEY_SET_VALUE,NULL,&reg,NULL)!=ERROR_SUCCESS)
        return 0;
    if (folder) rc=RegSetValueEx(reg,location,0,REG_SZ,(const BYTE *)folder,(lstrlen(folder)+1)*sizeof(TCHAR));
    else rc=RegDeleteValue(reg,location);
    RegCloseKey(reg);
    return rc==ERROR_SUCCESS || (!folder && rc==ERROR_FILE_NOT_FOUND);
}

/* DPAPI is optional on old Windows. Resolve from the system directory.
   Use current-user scope, never write a plaintext substitute. */
typedef BOOL (WINAPI *ProtectFn)(DATA_BLOB *,LPCWSTR,DATA_BLOB *,PVOID,void *,DWORD,DATA_BLOB *);
typedef BOOL (WINAPI *UnprotectFn)(DATA_BLOB *,LPWSTR *,DATA_BLOB *,PVOID,void *,DWORD,DATA_BLOB *);
static unsigned char *account(int write,const void *data,size_t n,size_t *len)
{
    static union { FARPROC raw; ProtectFn call; } protect;
    static union { FARPROC raw; UnprotectFn call; } unprotect;
    DATA_BLOB in,out={0};
    unsigned char *copy=NULL;
    if (!protect.raw || !unprotect.raw) {
        TCHAR path[MAX_PATH];
        HMODULE lib;
        UINT count=GetSystemDirectory(path,MAX_PATH);
        if (!count || count>MAX_PATH-14) return NULL;
        lstrcat(path,TEXT("\\crypt32.dll"));
        lib=LoadLibrary(path);
        if (!lib) return NULL;
        protect.raw=GetProcAddress(lib,"CryptProtectData");
        unprotect.raw=GetProcAddress(lib,"CryptUnprotectData");
        if (!protect.raw || !unprotect.raw) {
            protect.raw=unprotect.raw=NULL;
            FreeLibrary(lib);
            return NULL;
        }
    }
    in.pbData=(BYTE *)data;
    in.cbData=(DWORD)n;
    if (!(write ? protect.call(&in,L"AlwaysOnAI",NULL,NULL,NULL,1,&out) :
                  unprotect.call(&in,NULL,NULL,NULL,NULL,1,&out))) return NULL;
    if (out.cbData && out.cbData <= NET_LIMIT+8192u) {
        copy=calloc(1,out.cbData+8);
        if (copy) { memcpy(copy,out.pbData,out.cbData); *len=out.cbData; }
    }
    SecureZeroMemory(out.pbData,out.cbData);
    LocalFree(out.pbData);
    return copy;
}

static int random_bytes(unsigned char *p,DWORD bytes)
{
    HCRYPTPROV provider=0;
    int ok;
    if (!CryptAcquireContextA(&provider,NULL,NULL,PROV_RSA_FULL,CRYPT_VERIFYCONTEXT)) return 0;
    ok=CryptGenRandom(provider,bytes,p);
    CryptReleaseContext(provider,0);
    return ok;
}

static unsigned char *portable(int write,const unsigned char *data,size_t n,size_t *len)
{
    mbedtls_gcm_context ctx;
    unsigned char *buf;
    int ok;
    if (!write && n<=28) return NULL;
    *len=write ? n+28 : n-28;
    if (*len>NET_LIMIT+28) return NULL;
    buf=calloc(1,*len+8);
    if (!buf) return NULL;
    mbedtls_gcm_init(&ctx);
    ok=!mbedtls_gcm_setkey(&ctx,MBEDTLS_CIPHER_ID_AES,backup_key,256);
    if (write)
        ok=ok && random_bytes(buf,12) && !mbedtls_gcm_crypt_and_tag(&ctx,MBEDTLS_GCM_ENCRYPT,n,
            buf,12,NULL,0,data,buf+28,16,buf+12);
    else
        ok=ok && !mbedtls_gcm_auth_decrypt(&ctx,*len,data,12,NULL,0,data+12,16,data+28,buf);
    mbedtls_gcm_free(&ctx);
    if (!ok) { free(buf); return NULL; }
    return buf;
}

char *seal_record(const void *plain,size_t size,size_t *length)
{
    unsigned char *tmp;
    char *out;
    size_t n=0,cap;
    int backup=portable_mode==EXPORTING;
    if (!plain || !length || !size || size>NET_LIMIT) return NULL;
    tmp=backup ? portable(1,plain,size,&n) : account(1,plain,size,&n);
    if (!tmp) return NULL;
    cap=(n+2)/3*4+1;
    out=malloc(cap+3);
    if (out) {
        memcpy(out,backup ? "B1." : "A1.",3);
        if (mbedtls_base64_encode((unsigned char *)out+3,cap,length,tmp,n)) { free(out); out=NULL; }
        else *length+=3;
    }
    free(tmp);
    return out;
}

char *unseal_record(const void *encoded,size_t size,size_t *length)
{
    const unsigned char *s=encoded;
    unsigned char *raw,*plain=NULL;
    size_t n;
    if (!s || !length || size<7 || size>2*NET_LIMIT || s[1]!='1' || s[2]!='.' ||
        (s[0]!='A' && !(s[0]=='B' && (portable_mode==IMPORTING || portable_mode==EXPORTING)))) return NULL;
    raw=malloc(size);
    if (raw && !mbedtls_base64_decode(raw,size,&n,s+3,size-3) && n)
        plain=s[0]=='A' ? account(0,raw,n,length) : portable(0,raw,n,length);
    free(raw);
    return (char *)plain;
}

int restoring_backup(void) { return portable_mode==IMPORTING; }

/* Hash each regular file including its fixed-length name. Combine the
   digests without depending on the enumeration order of FAT vs NTFS. */
static int backup_contents(const TCHAR *folder,unsigned char digest[32])
{
    WIN32_FIND_DATA fd;
    TCHAR path[MAX_PATH];
    HANDLE search,f;
    int ok=1, i,found=0;
    unsigned char block[4096],sum[32];
    DWORD n;
    mbedtls_sha256_context ctx;
    memset(digest,0,32);
    lstrcpy(path,folder); lstrcat(path,TEXT("*.ai?"));
    search=FindFirstFile(path,&fd);
    if (search==INVALID_HANDLE_VALUE) return 0;
    do {
        if (lstrlen(fd.cFileName)!=12 || (lstrcmpi(fd.cFileName+8,TEXT(".aic")) &&
            lstrcmpi(fd.cFileName+8,TEXT(".aim")))) continue;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) {
            ok=0; break;
        }
        lstrcpy(path,folder); lstrcat(path,fd.cFileName);
        f=CreateFile(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,NULL);
        if (f==INVALID_HANDLE_VALUE) { ok=0; break; }
        for (i=0;i<12;++i) block[i]=(unsigned char)fd.cFileName[i];
        mbedtls_sha256_init(&ctx);
        ok=!mbedtls_sha256_starts(&ctx,0) && !mbedtls_sha256_update(&ctx,block,12);
        while (ok) {
            if (!ReadFile(f,block,sizeof(block),&n,NULL)) { ok=0; break; }
            if (!n) break;
            ok=!mbedtls_sha256_update(&ctx,block,n);
        }
        CloseHandle(f);
        ok=ok && !mbedtls_sha256_finish(&ctx,sum);
        mbedtls_sha256_free(&ctx);
        if (!ok) break;
        for (i=0;i<32;++i) digest[i]^=sum[i];
        if (!lstrcmpi(fd.cFileName+8,TEXT(".aic"))) found=1;
    } while (FindNextFile(search,&fd));
    ok=ok && found && GetLastError()==ERROR_NO_MORE_FILES;
    FindClose(search);
    return ok;
}

/* The last file committed is a password-authenticated inventory. Verify
   it before touching the destination. Each record also has its own tag. */
int backup_chats(const TCHAR *folder,const TCHAR *live,const char *pass,int action,int *added)
{
    TCHAR path[MAX_PATH];
    unsigned char info[76], digest[32], *check=NULL;
    HANDLE f;
    DWORD count;
    size_t n;
    int ok=0;
    *added=0;
    if (!pass || !*pass || !folder || !live || lstrlen(live)>MAX_PATH-14 || lstrlen(folder)>MAX_PATH-14 ||
        (action!=EXPORTING && action!=IMPORTING) || !valid_root(folder)) return 0;
    lstrcpy(path,folder); lstrcat(path,TEXT("backup.info"));
    if (action==EXPORTING) {
        if (!random_bytes(info,16)) return 0;
    } else {
        if (GetFileAttributes(path)&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE)) return 0;
        f=CreateFile(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,NULL);
        if (f==INVALID_HANDLE_VALUE) return 0;
        ok=GetFileSize(f,NULL)==sizeof(info) && ReadFile(f,info,sizeof(info),&count,NULL) && count==sizeof(info);
        CloseHandle(f);
        if (!ok) return 0;
        ok=0;
    }
    if (mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,(const unsigned char *)pass,strlen(pass),
        info,16,600000,32,backup_key)) goto done;
    portable_mode=action;
    if (action==EXPORTING) {
        lstrcpy(target,folder);
        if (!copy_encrypted_chats(live,added,1) || !*added || !backup_contents(folder,digest)) goto done;
        check=portable(1,digest,32,&n);
        if (!check || n!=60) goto done;
        memcpy(info+16,check,n);
        f=CreateFile(path,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
        if (f==INVALID_HANDLE_VALUE) goto done;
        ok=WriteFile(f,info,sizeof(info),&count,NULL) && count==sizeof(info) && FlushFileBuffers(f);
        CloseHandle(f);
    } else {
        check=portable(0,info+16,60,&n);
        if (!check || n!=32 || !backup_contents(folder,digest) || memcmp(digest,check,32)) goto done;
        lstrcpy(target,live);
        ok=copy_encrypted_chats(folder,added,0);
    }
done:
    free(check);
    SecureZeroMemory(backup_key,sizeof(backup_key));
    portable_mode=0;
    *target=0;
    return ok;
}

static int info_box(HWND w,const char *s,UINT flags)
{
    TCHAR *text=to_transcript(s);
    int result=text ? seed_message(w,text,TEXT("AlwaysOn AI"),flags) : IDCANCEL;
    free(text);
    return result;
}

typedef struct { int action; char *pass; } Password;
static INT_PTR CALLBACK password_proc(HWND w,UINT msg,WPARAM wp,LPARAM lp)
{
    static Password *options;
    if (msg==WM_INITDIALOG) {
        local_font(w);
        options=(Password *)lp;
        SendDlgItemMessage(w,81,EM_SETLIMITTEXT,120,0);
        SendDlgItemMessage(w,82,EM_SETLIMITTEXT,120,0);
        if (options->action==IMPORTING) {
            ShowWindow(GetDlgItem(w,82),SW_HIDE);
            ShowWindow(GetDlgItem(w,83),SW_HIDE);
        }
        return TRUE;
    }
    if (msg==WM_CLOSE || (msg==WM_COMMAND && wp==IDCANCEL)) { EndDialog(w,IDCANCEL); return TRUE; }
    if (msg==WM_COMMAND && wp==IDOK) {
        TCHAR a[121],b[121];
        int n=GetDlgItemText(w,81,a,121);
        int m=GetDlgItemText(w,82,b,121);
        if (n>=10 && (options->action==IMPORTING || (n==m && !memcmp(a,b,n*sizeof(*a)))))
            options->pass=to_utf8(a);
        SecureZeroMemory(a,sizeof(a));
        SecureZeroMemory(b,sizeof(b));
        if (!options->pass) {
            SetDlgItemText(w,84,L10N(TEXT("密码不足 10 个字符或两次输入不一致。"),TEXT("Too short or passwords do not match.")));
            return TRUE;
        }
        SetDlgItemText(w,81,TEXT(""));
        SetDlgItemText(w,82,TEXT(""));
        EndDialog(w,IDOK);
        return TRUE;
    }
    return FALSE;
}

static int pick_folder(HWND w,TCHAR *folder,int action)
{
    BROWSEINFO pick={0};
    LPITEMIDLIST item;
    TCHAR display[MAX_PATH];
    int ok;
    pick.hwndOwner=w;
    pick.pszDisplayName=display;
    pick.ulFlags=BIF_RETURNONLYFSDIRS | BIF_EDITBOX;
    /* The shell dialog uses a system font, not our private font. */
    pick.lpszTitle=action==EXPORTING ? (use_english || han_mode==1 ? TEXT("Create a new backup here") : TEXT("在此新建备份子目录")) :
                   action==IMPORTING ? (use_english || han_mode==1 ? TEXT("Select the folder containing backup.info") : TEXT("选择含 backup.info 的备份目录")) :
                   (use_english || han_mode==1 ? TEXT("Select a folder for encrypted chats") : TEXT("选择加密对话的保存目录"));
    item=SHBrowseForFolder(&pick);
    if (!item) return 0;
    ok=SHGetPathFromIDList(item,folder);
    CoTaskMemFree(item);
    return ok && slash(folder) ? 1 : -1;
}

typedef struct {
    const TCHAR *folder, *live;
    const char *pass;
    int action, added, ok;
    HANDLE thread;
} StorageTask;

/* Folder pickers and registry changes stay on the UI thread. The worker
   only uses already resolved paths, even for the shell's default folder. */
static DWORD WINAPI transfer_worker(void *arg)
{
    StorageTask *t=arg;
    if (t->action==EXPORTING || t->action==IMPORTING) {
        t->ok=backup_chats(t->folder,t->live,t->pass,t->action,&t->added);
    } else {
        int legacy=t->action==MIGRATING;
        lstrcpy(target,legacy ? t->live : t->folder);
        t->ok=legacy ? chats_import(t->folder,&t->added) : copy_encrypted_chats(t->live,&t->added,0);
        *target=0;
    }
    return 0;
}

static INT_PTR CALLBACK wait_proc(HWND w,UINT msg,WPARAM wp,LPARAM lp)
{
    static StorageTask *task;
    if (msg==WM_INITDIALOG) {
        DWORD tid;
        task=(StorageTask *)lp;
        local_font(w);
        SetDlgItemText(w,86,L10N(TEXT("正在处理并核对对话，请稍候。"),
                                 TEXT("Processing and verifying chats. Please wait.")));
        if (SetTimer(w,87,200,NULL))
            task->thread=CreateThread(NULL,0,transfer_worker,task,0,&tid);
        if (!task->thread) EndDialog(w,IDCANCEL);
        return TRUE;
    }
    if (msg==WM_TIMER && wp==87) {
        if (WaitForSingleObject(task->thread,0)==WAIT_OBJECT_0) {
            KillTimer(w,87);
            EndDialog(w,IDOK);
        } else {
            SetDlgItemText(w,87,TEXT("...")+(GetTickCount()/400)%3);
        }
        return TRUE;
    }
    /* The owner and password must outlive the worker. Do not detach it. */
    return msg==WM_CLOSE || (msg==WM_COMMAND && (wp==IDCANCEL || wp==IDOK));
}

static int transfer(HWND owner,int action,const TCHAR *folder,const TCHAR *live,const char *pass,int *added)
{
    StorageTask t={0};
    t.action=action;
    t.folder=folder;
    t.live=live;
    t.pass=pass;
    DialogBoxParam(GetModuleHandle(NULL),MAKEINTRESOURCE(112),owner,wait_proc,(LPARAM)&t);
    if (!t.thread) return 0;
    /* Normally already signaled. Also join if the dialog was destroyed. */
    WaitForSingleObject(t.thread,INFINITE);
    CloseHandle(t.thread);
    *added=t.added;
    return t.ok;
}

void storage_action(HWND owner,int action)
{
    TCHAR folder[MAX_PATH],live[MAX_PATH];
    Password options={0};
    int ok=0,added=0,available=chat_storage(live),r;
    char message[256];
    if (action==MIGRATING) {
        if (info_box(owner,L10N("将旧版对话加密导入当前目录？原来的明文文件会保留，核对后可自行删除。",
            "Import old chats into the encrypted folder? Original plain-text files will remain."),
            MB_ICONQUESTION|MB_YESNO|MB_DEFBUTTON2)!=IDYES) return;
        ok=available && usual(folder,1) && transfer(owner,action,folder,live,NULL,&added);
    } else {
        r=action==2 ? (usual(folder,0) ? 1 : -1) : pick_folder(owner,folder,action);
        if (!r) return;
        if (r<0) goto report;
        if (action==1 || action==2) {
            if (available && !lstrcmpi(folder,live)) {
                ok=save_location(action==1 ? folder : NULL);
                goto report;
            }
            if (info_box(owner,available ?
                L10N("复制对话并切换到此目录？原目录保留。若新目录已有其他对话，会合并显示。",
                     "Copy chats and switch folders? Existing chats will be merged. Old files will remain.") :
                L10N("旧目录不可用。跳过复制并切换到新目录吗？","Old folder unavailable. Switch without copying?"),
                MB_ICONQUESTION|MB_YESNO|MB_DEFBUTTON2)!=IDYES) return;
            ok=!available || transfer(owner,action,folder,live,NULL,&added);
            if (ok) ok=save_location(action==1 ? folder : NULL);
        } else if (available && (action==EXPORTING || action==IMPORTING)) {
            options.action=action;
            if (DialogBoxParam(GetModuleHandle(NULL),MAKEINTRESOURCE(use_english?210:110),owner,
                password_proc,(LPARAM)&options)!=IDOK) return;
            if (action==EXPORTING) {
                char name[64];
                TCHAR *label;
                wsprintfA(name,"AlwaysOnAI-backup-%08X",GetTickCount());
                label=to_native(name);
                if (label && lstrlen(folder)<MAX_PATH-48) {
                    lstrcat(folder,label);
                    ok=CreateDirectory(folder,NULL) && slash(folder);
                }
                free(label);
            } else ok=1;
            if (ok) ok=transfer(owner,action,folder,live,options.pass,&added);
            SecureZeroMemory(options.pass,strlen(options.pass));
            free(options.pass);
        }
    }
report:
    if (!ok) {
        info_box(owner,action==IMPORTING ?
            L10N("恢复未完成。请核对密码、备份完整性和保存目录。已导入的对话会保留。",
                 "Restore incomplete. Check the password, backup integrity and storage. Imported chats are kept.") :
            L10N("操作未完成。请检查目录、账户加密、对话内容和磁盘空间。原文件保留，已复制的记录未删除。空目录不能备份。",
                 "Incomplete. Check the folder, account encryption, data and free space. Originals and any copies remain. Cannot back up an empty folder."),
            MB_OK|MB_ICONWARNING);
    } else {
        wsprintfA(message,action==EXPORTING ? L10N("已备份 %d 个对话。请保管完整的备份目录和密码。","Backed up %d chats. Keep the whole backup folder and password.") :
            L10N("操作成功，新增 %d 个对话。原文件保留。","Done. Added %d chats. Original files kept."),added);
        info_box(owner,message,MB_OK);
    }
}
