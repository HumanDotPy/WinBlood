// Session history only. Keep the exact shell item returned by PostDeleteItem.
// Never look up a recycled file by its original name or invoke global Shell undo.
typedef struct {
    WCHAR original[1400], live[1400];
    BY_HANDLE_FILE_INFORMATION stamp;
    IShellItem *bin;
} Change;
typedef struct { int count,done,rename; Change items[]; } Batch;
static Batch *history[32];
static int cursor,depth,busy;

static HANDLE inspect(const WCHAR *path,BY_HANDLE_FILE_INFORMATION *info,DWORD access) {
    HANDLE h=CreateFileW(path,FILE_READ_ATTRIBUTES|access,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        NULL,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if(h==INVALID_HANDLE_VALUE) return NULL;
    if(GetFileInformationByHandle(h,info)&&!(info->dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)
        &&(info->nFileIndexHigh||info->nFileIndexLow)) return h;
    CloseHandle(h);
    return NULL;
}
static int stamp_path(const WCHAR *path,BY_HANDLE_FILE_INFORMATION *s) {
    HANDLE h=inspect(path,s,0);
    if(!h) return 0;
    CloseHandle(h);
    return 1;
}
static int same_item(const BY_HANDLE_FILE_INFORMATION *a,const BY_HANDLE_FILE_INFORMATION *b) {
    return a->dwVolumeSerialNumber==b->dwVolumeSerialNumber&&a->nFileIndexHigh==b->nFileIndexHigh&&
        a->nFileIndexLow==b->nFileIndexLow&&!CompareFileTime(&a->ftCreationTime,&b->ftCreationTime)&&
        !CompareFileTime(&a->ftLastWriteTime,&b->ftLastWriteTime)&&a->nFileSizeHigh==b->nFileSizeHigh&&
        a->nFileSizeLow==b->nFileSizeLow&&a->dwFileAttributes==b->dwFileAttributes;
}
static int missing(const WCHAR *path) {
    return GetFileAttributesW(path)==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND;
}
static void discard(Batch *b) {
    for(int i=0;i<b->count;i++) if(b->items[i].bin) b->items[i].bin->lpVtbl->Release(b->items[i].bin);
    free(b);
}
static void trim_history(int keep) {
    while(depth>keep) discard(history[--depth]);
    cursor=depth;
}
static void remember(Batch *b) {
    trim_history(cursor);
    if(depth==ARRAYSIZE(history)) {
        discard(history[0]);
        memmove(history,history+1,(--depth)*sizeof(*history));
    }
    history[depth++]=b;
    cursor=depth;
}
static int rename_checked(Change *c,int forward) {
    const WCHAR *from=forward?c->original:c->live,*to=forward?c->live:c->original;
    BY_HANDLE_FILE_INFORMATION now;
    HANDLE h=inspect(from,&now,DELETE);
    if(!h) return 0;
    DWORD bytes=(DWORD)(wcslen(to)*sizeof(WCHAR)),size=sizeof(FILE_RENAME_INFO)+bytes;
    FILE_RENAME_INFO *r=calloc(1,size);
    int ok=0;
    if(r&&same_item(&now,&c->stamp)) {
        r->FileNameLength=bytes;
        memcpy(r->FileName,to,bytes);
        ok=SetFileInformationByHandle(h,FileRenameInfo,r,size);
    }
    DWORD error=GetLastError();
    free(r); CloseHandle(h);
    SetLastError(error);
    return ok;
}
static int record_rename(const WCHAR *from,const WCHAR *to) {
    Batch *b=calloc(1,sizeof(Batch)+sizeof(Change));
    if(!b) return 0;
    b->count=b->done=b->rename=1;
    Change *c=b->items;
    wcscpy(c->original,from); wcscpy(c->live,to);
    if(!stamp_path(from,&c->stamp)||!rename_checked(c,1)) { free(b); return 0; }
    remember(b);
    return 1;
}

typedef IFileOperationProgressSink Sink;
typedef struct { Sink api; LONG refs; Change *change; } RecycleSink;
static ULONG WINAPI rs_add(Sink *s) { return InterlockedIncrement(&((RecycleSink*)s)->refs); }
static ULONG WINAPI rs_release(Sink *s) { return InterlockedDecrement(&((RecycleSink*)s)->refs); }
static HRESULT WINAPI rs_query(Sink *s,REFIID id,void **out) {
    *out=NULL;
    if(!IsEqualIID(id,&IID_IUnknown)&&!IsEqualIID(id,&IID_IFileOperationProgressSink)) return E_NOINTERFACE;
    *out=s; rs_add(s); return S_OK;
}
static HRESULT WINAPI rs_ok(Sink *s) { return S_OK; }
static HRESULT WINAPI rs_finish(Sink *s,HRESULT result) { return S_OK; }
static HRESULT WINAPI rs_progress(Sink *s,UINT total,UINT done) { return S_OK; }
static HRESULT WINAPI rs_pre(Sink *s,DWORD flags,IShellItem *item) {
    Change *c=((RecycleSink*)s)->change;
    BY_HANDLE_FILE_INFORMATION now;
    return (flags&TSF_DELETE_RECYCLE_IF_POSSIBLE)&&stamp_path(c->original,&now)&&same_item(&now,&c->stamp)?S_OK:E_ABORT;
}
static HRESULT WINAPI rs_post(Sink *s,DWORD flags,IShellItem *item,HRESULT result,IShellItem *bin) {
    Change *c=((RecycleSink*)s)->change;
    if(SUCCEEDED(result)&&bin&&!c->bin) {
        bin->lpVtbl->AddRef(bin);
        c->bin=bin;
    }
    return S_OK;
}
static HRESULT WINAPI rs_new(Sink *s,DWORD f,IShellItem *d,LPCWSTR n) { return E_ABORT; }
static HRESULT WINAPI rs_renamed(Sink *s,DWORD f,IShellItem *i,LPCWSTR n,HRESULT hr,IShellItem *o) { return S_OK; }
static HRESULT WINAPI rs_transfer(Sink *s,DWORD f,IShellItem *i,IShellItem *d,LPCWSTR n) { return E_ABORT; }
static HRESULT WINAPI rs_transferred(Sink *s,DWORD f,IShellItem *i,IShellItem *d,LPCWSTR n,HRESULT hr,IShellItem *o) { return S_OK; }
static HRESULT WINAPI rs_created(Sink *s,DWORD f,IShellItem *d,LPCWSTR n,LPCWSTR t,DWORD a,HRESULT hr,IShellItem *o) { return S_OK; }
static IFileOperationProgressSinkVtbl recycle_vtable={
    rs_query,rs_add,rs_release,rs_ok,rs_finish,rs_new,rs_renamed,rs_transfer,rs_transferred,
    rs_transfer,rs_transferred,rs_pre,rs_post,rs_new,rs_created,rs_progress,rs_ok,rs_ok,rs_ok
};
static int recycle_change(Change *c,int forward) {
    BY_HANDLE_FILE_INFORMATION now;
    if(forward) {
        if(c->bin||!stamp_path(c->original,&now)||!same_item(&now,&c->stamp)) return 0;
    } else if(!c->bin||!missing(c->original)||!stamp_path(c->live,&now)||!same_item(&now,&c->stamp)) return 0;
    RecycleSink sink={{&recycle_vtable},1,c};
    IFileOperation *op=NULL;
    IShellItem *item=NULL;
    WCHAR path[1400];
    wcscpy(path,c->original);
    WCHAR *leaf=wcsrchr(path,L'\\');
    if(!leaf) return 0;
    if(!forward) {
        if(leaf==path+2) leaf++; // retain the slash in a drive root
        *leaf=0;
    }
    HRESULT hr=SHCreateItemFromParsingName(path,NULL,&IID_IShellItem,(void**)&item);
    if(FAILED(hr)) return 0;
    hr=CoCreateInstance(&CLSID_FileOperation,NULL,CLSCTX_INPROC_SERVER,&IID_IFileOperation,(void**)&op);
    if(SUCCEEDED(hr)) {
        hr=op->lpVtbl->SetOwnerWindow(op,g_fm_hwnd);
        if(SUCCEEDED(hr)) hr=op->lpVtbl->SetOperationFlags(op,FOF_NOERRORUI|FOF_SILENT|FOFX_EARLYFAILURE|
            (forward?FOFX_RECYCLEONDELETE|FOF_WANTNUKEWARNING:FOF_RENAMEONCOLLISION));
        if(SUCCEEDED(hr)) hr=forward?op->lpVtbl->DeleteItem(op,item,&sink.api):
            op->lpVtbl->MoveItem(op,c->bin,item,wcsrchr(c->original,L'\\')+1,NULL);
        if(SUCCEEDED(hr)) hr=op->lpVtbl->PerformOperations(op);
        op->lpVtbl->Release(op);
    }
    item->lpVtbl->Release(item);
    if(FAILED(hr)||!c->bin) return 0;
    if(forward) {
        PWSTR bin=NULL;
        if(FAILED(c->bin->lpVtbl->GetDisplayName(c->bin,SIGDN_FILESYSPATH,&bin))) return 0;
        int fits=wcslen(bin)<ARRAYSIZE(c->live);
        if(fits) wcscpy(c->live,bin);
        CoTaskMemFree(bin);
        return fits&&stamp_path(c->live,&now)&&same_item(&now,&c->stamp);
    }
    if(!stamp_path(c->original,&now)||!same_item(&now,&c->stamp)) return 0;
    c->bin->lpVtbl->Release(c->bin); c->bin=NULL;
    return 1;
}
static int replay(Batch *b,int forward) {
    while(forward?b->done<b->count:b->done>0) {
        Change *c=&b->items[forward?b->done:b->done-1];
        if(!(b->rename?rename_checked(c,forward):recycle_change(c,forward))) return 0;
        b->done+=forward?1:-1;
    }
    return 1;
}
static void history_action(int redo) {
    if(busy||address_mode||(redo?cursor==depth:!cursor)) return;
    busy=1;
    Batch *b=history[redo?cursor:cursor-1];
    if(redo&&!b->rename) {
        for(int i=b->done;i<b->count;i++) if(b->items[i].stamp.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) {
            if(MessageBoxW(g_fm_hwnd,L"Recycle these items again? Contents inside folders may have changed.",
                L"Files",MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)!=IDYES) { busy=0; return; }
            break;
        }
    }
    int ok=replay(b,redo);
    if(ok) cursor+=redo?1:-1;
    fm_load_dir(g_tabs[g_tab_cur].path);
    strcpy(g_status,ok?(redo?"Redone.":"Undone."):"Stopped. Item changed, missing or destination occupied. Check Recycle Bin.");
    busy=0;
}
static void recycle_selection(void) {
    if(!pick_count||busy||address_mode) return;
    if(pick_count>1024) { MessageBoxW(g_fm_hwnd,L"Select up to 1024 items at a time.",L"Files",MB_OK); return; }
    Batch *b=calloc(1,sizeof(Batch)+pick_count*sizeof(Change));
    if(!b) return;
    busy=1;
    WCHAR prompt[1580];
    for(int i=0;i<g_vis_cnt;i++) if(picked[g_vis[i]]) {
        Change *c=&b->items[b->count++];
        if(!fm_row_path(i,c->original,1400)||c->original[1]!=L':'||
            GetDriveTypeW((WCHAR[]){c->original[0],L':',L'\\',0})!=DRIVE_FIXED||
            !stamp_path(c->original,&c->stamp)) goto failed;
    }
    if(b->count!=pick_count) goto failed;
    if(b->count==1) swprintf(prompt,ARRAYSIZE(prompt),L"Move this item to the Recycle Bin?\n\n%ls",b->items->original);
    else swprintf(prompt,ARRAYSIZE(prompt),L"Move %d selected items to the Recycle Bin?",b->count);
    if(MessageBoxW(g_fm_hwnd,prompt,L"Files",MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)!=IDYES) goto end;
    int ok=replay(b,1);
    fm_load_dir(g_tabs[g_tab_cur].path);
    if(b->done) {
        for(int i=b->done;i<b->count;i++) if(b->items[i].bin) b->items[i].bin->lpVtbl->Release(b->items[i].bin);
        b->count=b->done;
        remember(b); b=NULL;
    }
    if(ok) { strcpy(g_status,"Moved to Recycle Bin. Ctrl+Z to undo."); goto end; }
failed:
    strcpy(g_status,"Could not recycle all items. Check Recycle Bin and refresh.");
end:
    if(b) discard(b);
    busy=0;
    InvalidateRect(g_fm_hwnd,NULL,FALSE);
}
