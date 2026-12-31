#include "../seed.h"
int backup_chats(const TCHAR *folder,const TCHAR *live,const char *pass,int action,int *added);
static void verify(const char *q,const char *a,void *data)
{
    if (!strcmp(q,"备份") && !strcmp(a,"恢复")) ++*(int *)data;
}

int backup_test(void)
{
    TCHAR temp[MAX_PATH],root[MAX_PATH],folder[MAX_PATH],store[MAX_PATH],path[MAX_PATH],*native;
    DWORD n=GetTempPath(MAX_PATH,temp);
    int i,ok=0,added,received=0;
    HANDLE f;
    char id[9]={0};
    ChatEntry e;
    static const char password[]="local-test-仅测试";
    if (!n || n>MAX_PATH-65 || !GetTempFileName(temp,TEXT("bkp"),0,root) ||
        !DeleteFile(root) || !CreateDirectory(root,NULL)) return 0;
    chat_test_dir(root);
    lstrcpy(folder,root); lstrcat(folder,TEXT("\\backup\\"));
    if (!CreateDirectory(folder,NULL) || !chat_storage(store) ||
        !chat_save(id,"备份","恢复") || !chat_get(id,&e)) goto done;
    strcpy(e.group,"Group"); e.pinned=1;
    if (!chat_set(&e) || !backup_chats(folder,store,password,3,&added) || added!=1 ||
        !chat_delete(id) || backup_chats(folder,store,"bad password",4,&added) || added ||
        chat_get(id,&e) || !backup_chats(folder,store,password,4,&added) || added!=1 ||
        !chat_get(id,&e) || strcmp(e.group,"Group") || !e.pinned ||
        !chat_load(id,verify,&received) || received!=1) goto done;
    native=to_native(id);
    if (!native) goto done;
    lstrcpy(path,folder); lstrcat(path,native); lstrcat(path,TEXT(".aic")); free(native);
    f=CreateFile(path,GENERIC_WRITE,0,NULL,OPEN_EXISTING,0,NULL);
    if (f==INVALID_HANDLE_VALUE) goto done;
    i=WriteFile(f,"BAD",3,&n,NULL) && n==3;
    CloseHandle(f);
    ok=i && !backup_chats(folder,store,password,4,&added) && !added;
done:
    if (*id) {
        chat_delete(id);
        native=to_native(id);
        if (native) {
            lstrcpy(path,folder); lstrcat(path,native); lstrcat(path,TEXT(".aim"));
            DeleteFile(path); path[lstrlen(path)-1]=TEXT('c'); DeleteFile(path); free(native);
        }
    }
    chat_test_dir(NULL);
    lstrcpy(path,folder); lstrcat(path,TEXT("backup.info")); DeleteFile(path);
    RemoveDirectory(folder);
    lstrcpy(path,root); lstrcat(path,TEXT("\\AlwaysOnAI\\Chats")); RemoveDirectory(path);
    lstrcpy(path,root); lstrcat(path,TEXT("\\AlwaysOnAI")); RemoveDirectory(path);
    if (!RemoveDirectory(root)) ok=0;
    return ok;
}
