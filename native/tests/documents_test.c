#include "../seed.h"

static int expect_document(Job *j,const char *tool,const char *name,const char *input,
                           int status,const char *text)
{
    char *out=NULL;
    int ok=document_tool(j,tool,name,input,&out)==status && out &&
        (!text || !strcmp(text,out));
    free(out);
    return ok;
}

/* Deny write/delete sharing during preview. */
static int preview_only(const TCHAR *path,int type,const char *text)
{
    HANDLE h=CreateFile(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
    char *preview;
    int kind=-1,ok;
    if(h==INVALID_HANDLE_VALUE) return 0;
    preview=local_preview(path,&kind);
    ok=kind==type && preview && !strcmp(preview,text);
    free(preview);
    CloseHandle(h);
    return ok;
}

static int html_test(Job *j,const TCHAR *path)
{
    const char *html="<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width\"><title>Hidden</title></head>"
        "<body><p>A &amp; B</p><script>hidden()</script></body></html>";
    char *out=NULL,*report=NULL;
    int ok=file_tool(j,"write_file","page.html",html,"utf8",NULL,&out)==1 &&
        document_tool(j,"check_html","page.html",NULL,&report)==1 &&
        report && !strncmp(report,"OK",2) && preview_only(path,0,"A & B");
    free(out); free(report);
    out=report=NULL;
    ok=ok && file_tool(j,"write_file","page.html","<img src=\"a.png\">","utf8",NULL,&out)==1 &&
        document_tool(j,"check_html","page.html",NULL,&report)==1 && report && strstr(report,"alt");
    free(out); free(report);
    return ok;
}

int documents_test(void)
{
    static const char *names[]={"sample.docx","sample.xlsx","sample.pptx"};
    static const char *texts[]={"标题 & <摘要>\n甲\t乙","品名\t数值\t备注\n茶\t-2.5\t=1+2\n水\t007\tA&B",
                                "第一页\n甲\n---\n第二页\n乙"};
    TCHAR base[MAX_PATH],dir[MAX_PATH],file[MAX_PATH];
    Job *j=calloc(1,sizeof(Job));
    DWORD n=GetTempPath(MAX_PATH,base);
    char *outside=NULL;
    int i,ok=0;
    if(!j) return 0;
    j->cancel=CreateEvent(NULL,TRUE,FALSE,NULL);
    if(!j->cancel || !n || n>MAX_PATH-56 || !GetTempFileName(base,TEXT("aod"),0,dir) ||
       !DeleteFile(dir) || !CreateDirectory(dir,NULL)) goto done;
    lstrcpy(j->root,dir); lstrcat(j->root,TEXT("\\work"));
    if(!CreateDirectory(j->root,NULL)) goto remove_base;
    lstrcpy(file,dir); lstrcat(file,TEXT("\\work-other.docx"));
    outside=to_utf8(file);
    j->mode=1;
    ok=outside && expect_document(j,"create_office",outside,"blocked",0,NULL) &&
        GetFileAttributes(file)==INVALID_FILE_ATTRIBUTES &&
        expect_document(j,"read_office","../work-other.docx",NULL,0,NULL);
    DeleteFile(file);
    for(i=0;i<3 && ok;i++) {
        TCHAR *name=to_native(names[i]);
        if(!name) {ok=0; break;}
        lstrcpy(file,j->root); lstrcat(file,TEXT("\\")); lstrcat(file,name);
        free(name);
        ok=expect_document(j,"create_office",names[i],texts[i],1,NULL) &&
           expect_document(j,"create_office",names[i],"replacement",0,NULL) &&
           expect_document(j,"read_office",names[i],NULL,1,texts[i]) &&
           preview_only(file,i,texts[i]);
        DeleteFile(file);
        ok=ok && save_preview_copy(file,texts[i],i==0?3:i) &&
           !save_preview_copy(file,"replacement",i==0?3:i) && preview_only(file,i,texts[i]);
        DeleteFile(file);
    }
    lstrcpy(file,j->root); lstrcat(file,TEXT("\\page.html"));
    ok=ok && html_test(j,file);
    DeleteFile(file);
    if(ok){
        char *source;
        ok=save_preview_copy(file,"<h1>page</h1>",0);
        source=local_source(file);
        ok=ok && source && !strcmp(source,"<h1>page</h1>");
        free(source);
        DeleteFile(file);
    }
    if(!RemoveDirectory(j->root)) ok=0;
remove_base:
    if(!RemoveDirectory(dir)) ok=0;
done:
    free(outside);
    if(j->cancel) CloseHandle(j->cancel);
    free(j);
    return ok;
}
