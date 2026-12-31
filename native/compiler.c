#include "seed.h"
#include "miniz.h"
#include "compiler_pack.h"

#define ITEMS (sizeof(cc_files)/sizeof(cc_files[0]))
#define PROGRAM_MAX (2u*1024*1024)

typedef struct Build {
    TCHAR dir[MAX_PATH], path[MAX_PATH];
    HANDLE locked[ITEMS+1];
    unsigned count;
    int src;
} Build;

static int canceled(Job *j) { return WaitForSingleObject(j->cancel,0)!=WAIT_TIMEOUT; }
static int allowed(Job *j,const char *title,char *body) {
    int ok=body && !canceled(j) && (j->mode==2 || confirm(j,title,body)==1);
    free(body);
    return ok && !canceled(j);
}
static TCHAR *part(Build *b,const TCHAR *name) {
    lstrcpy(b->path,b->dir);
    lstrcat(b->path,_T("\\"));
    lstrcat(b->path,name);
    return b->path;
}

/* Keep the reviewed source, compiler and libraries read-locked until exit. */
static HANDLE new_part(const TCHAR *path,const void *data,DWORD size) {
    DWORD n,off=0;
    BYTE buf[2048];
    HANDLE f=CreateFile(path,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    if(f==INVALID_HANDLE_VALUE) return NULL;
    if(!WriteFile(f,data,size,&n,NULL) || n!=size) goto fail;
    CloseHandle(f);
    f=CreateFile(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(f==INVALID_HANDLE_VALUE || GetFileSize(f,NULL)!=size) goto fail;
    while(off<size) {
        DWORD want=size-off>sizeof(buf)?sizeof(buf):size-off;
        if(!ReadFile(f,buf,want,&n,NULL) || n!=want || memcmp(buf,(const BYTE *)data+off,n)) goto fail;
        off+=n;
    }
    return f;
fail:
    if(f!=INVALID_HANDLE_VALUE) CloseHandle(f);
    DeleteFile(path);
    return NULL;
}

static int prepare(Build *b,Job *j,const char *source) {
    TCHAR temp[MAX_PATH],dir[MAX_PATH];
    HRSRC r=FindResourceA(NULL,MAKEINTRESOURCEA(404),MAKEINTRESOURCEA(10));
    HGLOBAL res=r?LoadResource(NULL,r):NULL;
    const void *blob=res?LockResource(res):NULL;
    DWORD n=GetTempPath(MAX_PATH,temp),off=0;
    BYTE *raw;
    unsigned i;
    int ok=0;
    if(!blob || !n || n>=MAX_PATH-80 || !valid_root(temp) ||
       !GetTempFileName(temp,_T("aoc"),0,dir) || !DeleteFile(dir) || !CreateDirectory(dir,NULL)) return 0;
    lstrcpy(b->dir,dir);
    if(!valid_root(dir)) return 0;
    raw=malloc(PACKED_RAW_SIZE);
    if(!raw) return 0;
    if(tinfl_decompress_mem_to_mem(raw,PACKED_RAW_SIZE,blob,SizeofResource(NULL,r),0)!=PACKED_RAW_SIZE) goto done;
    for(i=0;i<ITEMS;++i) {
        DWORD bytes=cc_files[i].size;
        if(canceled(j) || bytes>PACKED_RAW_SIZE-off || lstrlen(dir)+lstrlen(cc_files[i].name)+2>MAX_PATH) goto done;
        part(b,cc_files[i].name);
        if(!bytes) {
            if(!CreateDirectory(b->path,NULL)) goto done;
        } else {
            b->locked[i]=new_part(b->path,raw+off,bytes);
            if(!b->locked[i]) goto done;
            off+=bytes;
        }
        ++b->count;
    }
    if(off!=PACKED_RAW_SIZE) goto done;
    b->locked[ITEMS]=new_part(part(b,_T("main.c")),source,(DWORD)strlen(source));
    ok=b->src=b->locked[ITEMS]!=NULL;
done:
    free(raw);
    return ok;
}

static int cleanup(Build *b) {
    int ok=1;
    if(!b->dir[0]) return 1;
    if(b->src) {
        CloseHandle(b->locked[ITEMS]);
        if(!DeleteFile(part(b,_T("main.c")))) ok=0;
        if(!DeleteFile(part(b,_T("result.exe"))) && GetLastError()!=ERROR_FILE_NOT_FOUND) ok=0;
    }
    while(b->count) {
        unsigned i=--b->count;
        part(b,cc_files[i].name);
        if(b->locked[i]) {
            CloseHandle(b->locked[i]);
            if(!DeleteFile(b->path)) ok=0;
        } else if(!RemoveDirectory(b->path)) ok=0;
    }
    return RemoveDirectory(b->dir) && ok;
}

/* Only publish a completely linked PE of the requested architecture.
   Hold this same image open through the optional test, never run a
   workspace executable chosen by a tool argument. */
static HANDLE output_image(const TCHAR *file,int x64,char **bytes,DWORD *size) {
    HANDLE h=CreateFile(file,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL,NULL);
    BY_HANDLE_FILE_INFORMATION info;
    IMAGE_DOS_HEADER dos;
    IMAGE_FILE_HEADER pe;
    WORD magic;
    DWORD n,off;
    if(h==INVALID_HANDLE_VALUE) return NULL;
    if(!GetFileInformationByHandle(h,&info) || info.nFileSizeHigh || info.nFileSizeLow>PROGRAM_MAX ||
       info.nNumberOfLinks>1 || info.nFileSizeLow<128 ||
       (GetFileAttributes(file)&FILE_ATTRIBUTE_REPARSE_POINT)) goto bad;
    *size=info.nFileSizeLow;
    *bytes=malloc(*size);
    if(!*bytes || !ReadFile(h,*bytes,*size,&n,NULL) || n!=*size) goto bad;
    memcpy(&dos,*bytes,sizeof(dos));
    off=(DWORD)dos.e_lfanew;
    if(dos.e_magic!=IMAGE_DOS_SIGNATURE || off>*size-4-sizeof(pe)-2 ||
       memcmp(*bytes+off,"PE\0\0",4)) goto bad;
    memcpy(&pe,*bytes+off+4,sizeof(pe));
    memcpy(&magic,*bytes+off+4+sizeof(pe),2);
    if(pe.Machine!=(x64?IMAGE_FILE_MACHINE_AMD64:IMAGE_FILE_MACHINE_I386) ||
       magic!=(x64?IMAGE_NT_OPTIONAL_HDR64_MAGIC:IMAGE_NT_OPTIONAL_HDR32_MAGIC) ||
       (pe.Characteristics&IMAGE_FILE_DLL)) goto bad;
    return h;
bad:
    CloseHandle(h);
    return NULL;
}

int compile_c(Job *j,const char *path,const char *action,const char *arch,char **out) {
    const char *ext=path?strrchr(path,'.'):NULL;
    int x64=arch&&!strcmp(arch,"x64"),run=action&&!strcmp(action,"run"),rc=0;
    const char *target=x64?"x64":"x86";
    const char *error=L10N("请选择工作区中的单个 .c。仅支持 build/run 和 x86/x64。","Use a workspace .c, build/run and x86/x64.");
    char *source=NULL,*dest=NULL,*diag=NULL,*test=NULL,*image=NULL,*summary=NULL,*dir=NULL;
    TCHAR full[MAX_PATH],command[120],host[32];
    Build b={0};
    HANDLE lock=NULL;
    DWORD size;
    WCHAR *wide;
    *out=NULL;
    if(canceled(j)) { rc=-1; goto done; }
    if(!ext || lstrcmpiA(ext,".c") || (arch && !x64 && strcmp(arch,"x86")) ||
       (action && !run && strcmp(action,"build"))) goto done;
    if(!j->mode && !allowed(j,L10N("预览源码","Preview C source"),
          join(L10N("读取工作区中的 C 源码，编译前会再次确认。\r\n","Read C source for review before compiling.\r\n"),path,NULL))) {
        rc=-1; goto done;
    }
    rc=read_local(j,path,full,&source);
    if(rc!=1) { *out=source; source=NULL; goto done; }
    rc=0;
    wide=from_utf8(source);
    if(!source_preview_ok(wide)) { free(wide); goto done; }
    free(wide);
    dest=next_program(j,path);
    dir=to_utf8(j->root);
    error=L10N("无法选择新 EXE 路径。","Cannot choose an unused EXE path.");
    if(!dest || !dir) goto done;
    if(!allowed(j,L10N("编译 C 程序","Compile C program"),
        join("TinyCC ",target,"   ",dir,"\r\n",path," -> ",dest,"\r\n",
             L10N("只编译。包含指令可能读取目录外文件，诊断会发给模型。\r\n\r\n",
                  "Build only. Includes may read outside this folder. Diagnostics go to the model.\r\n\r\n"),source,NULL))){
        rc=-1; goto done;
    }
    error=L10N("无法在临时目录展开编译器。","Cannot prepare TinyCC in the temporary folder.");
    if(!prepare(&b,j,source)) { if(canceled(j)) rc=-1; goto done; }
    lstrcpy(command,_T("tcc.exe -B. -o result.exe main.c -luser32 -lgdi32"));
    rc=run_child(j,part(&b,x64?_T("x86_64-win32-tcc.exe"):_T("tcc.exe")),command,b.dir,0,&diag);
    if(rc!=1) {
        if(diag) *out=join("TinyCC ",target,"  ",path,"\r\n",diag,NULL);
        goto done;
    }
    rc=0;
    error=L10N("编译结果不是指定架构的普通程序或超过 2 MiB。","Missing, oversized or wrong-architecture program (max 2 MiB).");
    lock=output_image(part(&b,_T("result.exe")),x64,&image,&size);
    if(!lock) goto done;
    error=L10N("保存失败，未覆盖已有程序。","Save failed. No existing file overwritten.");
    rc=save_program(j,dest,image,size);
    if(rc!=1) goto done;
    summary=join(L10N("已生成 ","Built "),target,"  ",dest,"\r\n",diag,NULL);
    if(!run) { *out=summary; summary=NULL; goto done; }
    if(x64 && !GetEnvironmentVariable(_T("PROCESSOR_ARCHITEW6432"),host,32)) {
        *out=join(summary,L10N("\r\n仅完成编译，本机无法试跑 x64。","\r\nBuild only. Cannot test x64 on this host."),NULL);
        goto done;
    }
    if(!allowed(j,L10N("运行刚编译的程序","Test freshly compiled program"),
       join(target,"  ",dest,"\r\n",dir,"\r\n",
         L10N("程序以当前用户权限运行，可修改目录外文件、联网和启动子进程。限时 15 秒，停止不撤销操作，也不保证终止子进程。仅在理解代码时同意。\r\n\r\n",
              "Runs as you for up to 15s. May modify outside files, use the network and start children. Stopping cannot undo actions or guarantee stopping children. Review all code.\r\n\r\n"),source,NULL))) {
        rc=-1; goto done;
    }
    lstrcpy(command,_T("result.exe"));
    rc=run_child(j,b.path,command,j->root,0,&test);
    *out=join(summary,"\r\n",test,NULL);
done:
    if(lock) CloseHandle(lock);
    free(image);free(summary);free(source);free(dest);free(diag);free(test);free(dir);
    if(!cleanup(&b)) progress(j,L10N("临时编译目录未能完全清理。","Temporary build folder could not be fully cleaned."));
    if(!*out) *out=dupstr(rc<0?L10N("已取消。","Canceled."):error);
    return rc;
}
