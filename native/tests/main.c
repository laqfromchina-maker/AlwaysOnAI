#include "../seed.h"

int files_test(void);
int chats_test(void);
int backup_test(void);
int desktop_test(void);
int web_test(void);
int documents_test(void);
int instructions_test(void);
#ifdef SEED_C
int compiler_test(void);
#endif
void __cdecl __security_init_cookie(void);
static void emit(const char *s){
    DWORD wrote;
    if(s) WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),s,(DWORD)strlen(s),&wrote,NULL);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),"\r\n",2,&wrote,NULL);
}
int confirm(Job *j,const char *title,const char *preview){
    (void)title; (void)preview;
    SetEvent(j->cancel);
    return 0;
}
void progress(Job *j,const char *text){ (void)j; emit(text); }

static int api_key(Job *j){
    HANDLE input=GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode,n=0;
    if(!GetConsoleMode(input,&mode) || !SetConsoleMode(input, (mode|ENABLE_LINE_INPUT)&~ENABLE_ECHO_INPUT)) return 0;
    emit("Ready for hidden API key");
    if(!ReadConsoleA(input,j->key,sizeof(j->key)-1,&n,NULL)) n=0;
    SetConsoleMode(input,mode);
    while(n && (j->key[n-1]=='\n' || j->key[n-1]=='\r')) --n;
    j->key[n]=0;
    return n>8;
}

/* A failed summary must leave all four originals available, even if some
   were omitted from the request. A successful reply appends a fifth pair. */
static int original_pairs(Job *j){
    static const char *questions[]={"older-one","older-two","keep-1","keep-2"};
    Exchange *e=j->history.head;
    int i;
    for(i=0;i<4;++i){
        if(!e || strcmp(e->question,questions[i])) return 0;
        if(i<2){
            size_t n=i?4500:18000;
            if(strlen(e->answer)!=n || strspn(e->answer,i?"v":"u")!=n) return 0;
        }else if(strcmp(e->answer,i==2?"one":"two")) return 0;
        e=e->next;
    }
    return e && !strcmp(e->question,"summary-failure") && !strcmp(e->answer,"context-ok") && !e->next;
}

static int compaction_test(Job *j,char *answer){
    static const char *questions[]={"auto-summary","summary-failure","provider-retry"};
    int i;
    for(i=0;i<3;++i){
        int first=i==2?2100:18000,second=i==2?2100:4500;
        char *reply=NULL;
        int rc,ok;
        reset_history(j);
        j->compress=1;
        j->context=8*1024;j->model_limit=0;
        memset(answer,'u',first);answer[first]=0;
        remember(j,"older-one",answer);
        memset(answer,'v',second);answer[second]=0;
        remember(j,"older-two",answer);
        remember(j,"keep-1","one");
        remember(j,"keep-2","two");
        rc=run_agent(j,questions[i],&reply);
        ok=rc==1 && reply && !strcmp(reply,"context-ok") && j->prompt_tokens==201+i;
        if(ok && i==1) ok=original_pairs(j);
        if(!ok){ emit(questions[i]);emit(reply); }
        free(reply);
        if(!ok) return 0;
    }
    emit("Automatic summary, failed summary retention and provider retry PASS");
    return 1;
}

/* Each request starts from the same complete history. The two short recent
   pairs fit even the smallest budget, while the preceding pair does not. */
static int context_test(Job *j){
    static const struct {
        const char *question;
        int context,model_limit,usage;
    } cases[] = {
        {"budget-1m",1024*1024,0,410021},
        {"budget-256k",256*1024,0,221013},
        {"budget-8k",8*1024,0,101},
        {"model-8k",256*1024,8*1024,102},
        {"auto-8k",0,8*1024,103},
        {"no-history",-1,0,55}
    };
    char q[20],*reply=NULL,*answer=malloc(40*1024+1);
    int i,rc,ok=0;
    size_t k;
    if(!answer) return 0;
    answer[40*1024]=0;
    use_english=1;
    j->tools=0;j->compress=0;
    for(k=0;k<sizeof(cases)/sizeof(cases[0]);++k){
        reset_history(j);
        j->context=1024*1024;
        j->model_limit=0;
        for(i=1;i<=30;++i){
            wsprintfA(q,"q%d",i);
            memset(answer,'a'+(i-1)%26,40*1024);
            remember(j,q,answer);
        }
        remember(j,"q31","a31");
        remember(j,"q32","a32");
        j->context=cases[k].context;
        j->model_limit=cases[k].model_limit;
        rc=run_agent(j,cases[k].question,&reply);
        if(rc!=1 || !reply || strcmp(reply,"context-ok") || j->prompt_tokens!=cases[k].usage){
            emit(cases[k].question);
            emit(rc==1?"Unexpected response or usage.prompt_tokens":reply);
            goto done;
        }
        free(reply);reply=NULL;
    }
    if(!compaction_test(j,answer)) goto done;
    emit("Context budgets and reported prompt usage PASS");
    ok=1;
done:
    free(reply);free(answer);
    return ok;
}

static int task(Job *j,const char *port,int bad,int live){
    TCHAR tmp[MAX_PATH],file[MAX_PATH];
    char *result=NULL,*data=NULL,marker[32];
    int rc,ok=0;
    DWORD n=GetTempPath(MAX_PATH,tmp);
    if(!n || n>MAX_PATH-48 || !GetTempFileName(tmp,TEXT("aoi"),0,j->root) ||
       !DeleteFile(j->root) || !CreateDirectory(j->root,NULL)) return 0;
    if(!SetEnvironmentVariable(TEXT("APPDATA"),j->root) ||
       !SetEnvironmentVariable(TEXT("ALWAYSONAI_HOME"),j->root)) goto done;
    j->tools=1; j->mode=1; j->context=0;
    if(live){
        strcpy(j->model,"deepseek-flash");
        strcpy(j->url,"https://api.deepseek.com/chat/completions");
        if(!api_key(j)) goto done;
        wsprintfA(marker,"seed-%08x",GetTickCount());
    }else{
        if(!port || !*port || strlen(port)>5 || strspn(port,"0123456789")!=strlen(port)) goto done;
        wsprintfA(j->url,"http://127.0.0.1:%s/v1/chat/completions",port);
        strcpy(j->model,"mock");
        strcpy(j->key,"mock-test");
        strcpy(marker,"seed-123");
    }
    if(bad==3) {ok=context_test(j);goto done;}
    if(bad==2) {
        char *large=malloc(48*1024+1);
        if(!large) goto done;
        memset(large,'a',48*1024);large[48*1024]=0;
        j->context=8*1024;j->delegate=1;
        strcpy(j->effort,"high");
        remember(j,"q1",large);free(large);
        remember(j,"q2","a2");remember(j,"q3","a3");
        rc=run_agent(j,"group",&result);
        ok=rc==1 && result && !strcmp(result,"OK");
        if(!ok) emit(result);
        goto done;
    }
    if(file_tool(j,"write_file","in.txt",marker,"gbk",NULL,&data)!=1) goto done;
    free(data);data=NULL;
    rc=run_agent(j,live ?
        "调用 read_file 读取 in.txt，再调用 write_file 新建 out.txt，内容为读到的原文，不加引号或换行。禁止调用其他工具。完成后只回复 OK。" :
        "mock",&result);
    if(!rc) emit(result);
    if(bad){
        lstrcpy(file,j->root);lstrcat(file,TEXT("\\out.txt"));
        ok=!rc && GetFileAttributes(file)==INVALID_FILE_ATTRIBUTES;
    }else{
        ok=rc==1 && result && (live || !strcmp(result,"OK")) &&
           file_tool(j,"read_file","out.txt",NULL,NULL,NULL,&data)==1 && !strcmp(data,live?marker:"pass");
        if(ok) emit("Verified disk content and final answer.");
    }
done:
    free(result); free(data); reset_history(j);
    lstrcpy(file,j->root);lstrcat(file,TEXT("\\in.txt"));DeleteFile(file);
    lstrcpy(file,j->root);lstrcat(file,TEXT("\\out.txt"));DeleteFile(file);
    RemoveDirectory(j->root);
    return ok;
}
static int tests(Job *j){
    const char *cmd=GetCommandLineA(),*arg;
#ifdef SEED_C
    if(strstr(cmd," --cc")){
        use_english=1;
        if(!documents_test() || !web_test()) return 0;
        emit("PASS  DOCX, XLSX, PPTX, HTML and local preview");
        return compiler_test();
    }
#endif
    if((arg=strstr(cmd," --reject "))!=NULL){
        char *out=NULL;
        int ok;
        arg+=10;
        if(!*arg || strlen(arg)>5 || strspn(arg,"0123456789")!=strlen(arg)) return 0;
        wsprintfA(j->url,"https://127.0.0.1:%s/",arg);
        ok=http_request(j,NULL,&out)==0 && out && strstr(out,"证书验证失败")!=NULL;
        emit(out);free(out);
        return ok;
    }
    if((arg=strstr(cmd," --loop "))!=NULL) return task(j,arg+8,0,0);
    if((arg=strstr(cmd," --context "))!=NULL) return task(j,arg+11,3,0);
    if((arg=strstr(cmd," --delegate "))!=NULL) return task(j,arg+12,2,0);
    if((arg=strstr(cmd," --bad "))!=NULL) return task(j,arg+7,1,0);
    if(strstr(cmd," --live")) return task(j,NULL,0,1);
    if(strstr(cmd," --tls")){
        char *out=NULL;
        int ok;
        strcpy(j->url,"https://api.deepseek.com/models");
        ok=!http_request(j,NULL,&out) && out && strstr(out,"拒绝访问")!=NULL;
        emit(out);free(out);return ok;
    }
    if(!valid_url("https://api.deepseek.com/chat/completions") ||
       !valid_url("http://127.0.0.1:9090/v1/chat/completions") ||
       valid_url("http://example.com/") || valid_url("http://127.0.0.1.evil.example/") ||
       valid_url("https://host:123456/") || valid_url("https://host/?k=secret") ||
       valid_url("https://x@host/") || valid_url("https://h/\r\nX:1") ||
       utf8_valid("\xc0\x80",2) || utf8_valid("\xed\xa0\x80",3) ||
       !utf8_valid("\xf0\x9f\xa7\xaa",4)) return 0;
    emit("URL, UTF-8 PASS");
    if(!files_test()) return 0;
    emit("Files, encodings and approvals PASS");
    if(!chats_test()) return 0;
    emit("Chat history, restore, deletion and pagination PASS");
    if(!strstr(cmd," --quick")) {
        if(!backup_test()) return 0;
        emit("Portable backup, password, integrity and restoration PASS");
    }
    if(!desktop_test()) return 0;
    emit("Desktop checks, JS execution, cancellation PASS");
    if(!documents_test() || !web_test()) return 0;
    emit("Office documents, HTML, local preview PASS");
    if(!instructions_test()) return 0;
    emit("Global instructions and approvals PASS");
#ifdef SEED_C
    if(!compiler_test()) return 0;
#endif
    return 1;
}
void __cdecl seed_entry(void){
    static Job j;
    int ok;
    __security_init_cookie();
    j.cancel=CreateEvent(NULL,TRUE,FALSE,NULL);
    ok=j.cancel && tests(&j);
    SecureZeroMemory(j.key,sizeof(j.key));
    if(j.cancel) CloseHandle(j.cancel);
    emit(ok?"PASS":"FAIL");
    ExitProcess(!ok);
}
