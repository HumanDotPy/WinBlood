// Recent shortcuts are read on demand, never added to the persisted app catalog.
typedef struct { FILETIME modified; WCHAR name[MAX_PATH]; } Recent;
static void recent_insert(Recent *list,int *count,const WCHAR *name,FILETIME modified) {
    int i=0;
    while(i<*count&&CompareFileTime(&list[i].modified,&modified)>=0) i++;
    if(i>=20) return;
    if(*count<20) (*count)++;
    memmove(list+i+1,list+i,(*count-i-1)*sizeof(*list));
    list[i].modified=modified;
    wcscpy(list[i].name,name);
}
static void recent_documents(Display *d) {
    WCHAR dir[MAX_PATH],path[2*MAX_PATH+8];
    Recent list[20];
    int count=0;
    if(SUCCEEDED(SHGetFolderPathW(NULL,CSIDL_RECENT,NULL,SHGFP_TYPE_CURRENT,dir))) {
        swprintf(path,ARRAYSIZE(path),L"%ls\\*.lnk",dir);
        WIN32_FIND_DATAW item;
        HANDLE find=FindFirstFileW(path,&item);
        if(find!=INVALID_HANDLE_VALUE) {
            do {
                if(item.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_SYSTEM)) continue;
                recent_insert(list,&count,item.cFileName,item.ftLastWriteTime);
            } while(FindNextFileW(find,&item));
            FindClose(find);
        }
    }
    HMENU menu=CreatePopupMenu();
    if(!count) AppendMenuW(menu,MF_GRAYED,0,L"No recent documents");
    for(int i=0;i<count;i++) {
        WCHAR text[MAX_PATH]; wcscpy(text,list[i].name);
        WCHAR *dot=wcsrchr(text,'.'); if(dot) *dot=0;
        for(WCHAR *p=text;*p;p++) if(*p=='&') *p=0xff06;
        AppendMenuW(menu,MF_STRING,i+1,text);
    }
    SetForegroundWindow(d->rail);
    int id=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON|TPM_BOTTOMALIGN,
        d->bounds.left+px(d,12),d->bounds.bottom-d->h,0,d->rail,NULL);
    DestroyMenu(menu);
    if(id>0&&id<=count) {
        swprintf(path,ARRAYSIZE(path),L"%ls\\%ls",dir,list[id-1].name);
        if((INT_PTR)ShellExecuteW(NULL,L"open",path,NULL,NULL,SW_SHOWNORMAL)<=32) MessageBeep(MB_ICONWARNING);
    }
}
static int confirm_session(Entry *entry) {
    if(testing) return 0;
    HMENU menu=CreatePopupMenu();
    if(!menu) return 0;
    AppendMenuW(menu,MF_GRAYED,0,L"Applies to Windows and all open desktops");
    AppendMenuW(menu,MF_STRING,1,L"Cancel");
    AppendMenuW(menu,MF_STRING,2,entry->name);
    POINT p; GetCursorPos(&p);
    SetForegroundWindow(current->rail);
    int choice=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,current->rail,NULL);
    DestroyMenu(menu);
    return choice==2&&!stopping;
}
