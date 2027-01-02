// Request one shell object for the entire visible selection. A missing
// child cancels construction instead of silently transferring a subset.
static HRESULT fm_group(REFIID iid,void **out) {
    *out=NULL;
    if(!pick_count) return E_INVALIDARG;
    WCHAR path[1100];
    if(!utf8_to_wide_ext(g_tabs[g_tab_cur].path,path,ARRAYSIZE(path))) return E_INVALIDARG;
    IShellItem *dir=NULL;
    IShellFolder *folder=NULL;
    HRESULT hr=SHCreateItemFromParsingName(path,NULL,&IID_IShellItem,(void**)&dir);
    if(FAILED(hr)) return hr;
    hr=dir->lpVtbl->BindToHandler(dir,NULL,&BHID_SFObject,&IID_IShellFolder,(void**)&folder);
    dir->lpVtbl->Release(dir);
    if(FAILED(hr)) return hr;
    int count=pick_count,n=0;
    PIDLIST_RELATIVE *ids=calloc(count,sizeof(*ids));
    if(!ids) hr=E_OUTOFMEMORY;
    for(int i=0;SUCCEEDED(hr)&&i<g_vis_cnt;i++) {
        if(!picked[g_vis[i]]) continue;
        WCHAR child[MAX_PATH];
        if(n>=count||!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,g_rows[g_vis[i]].name,-1,child,ARRAYSIZE(child))) {
            hr=E_INVALIDARG; break;
        }
        hr=folder->lpVtbl->ParseDisplayName(folder,g_fm_hwnd,NULL,child,NULL,&ids[n],NULL);
        if(SUCCEEDED(hr)) n++;
    }
    if(SUCCEEDED(hr)&&n==count)
        hr=folder->lpVtbl->GetUIObjectOf(folder,g_fm_hwnd,n,(PCUITEMID_CHILD_ARRAY)ids,iid,NULL,out);
    else if(SUCCEEDED(hr)) hr=E_FAIL;
    for(int j=0;j<n;j++) CoTaskMemFree((void*)ids[j]);
    free(ids);
    folder->lpVtbl->Release(folder);
    return hr;
}

static int fm_dragging;
static void fm_drag(void) {
    IDataObject *data=NULL;
    if(FAILED(fm_group(&IID_IDataObject,(void**)&data))) { MessageBeep(MB_ICONWARNING); return; }
    DWORD effect=0;
    fm_dragging=1;
    HRESULT hr=SHDoDragDrop(g_fm_hwnd,data,NULL,DROPEFFECT_COPY|DROPEFFECT_MOVE|DROPEFFECT_LINK,&effect);
    fm_dragging=0;
    data->lpVtbl->Release(data);
    if(hr==DRAGDROP_S_DROP&&IsWindow(g_fm_hwnd)) fm_load_dir(g_tabs[g_tab_cur].path);
}

// Route native drops through the shell folder under the pointer. Reject
// our own background, non-list chrome, and already selected source folders.
typedef struct {
    IDropTarget api;
    LONG refs;
    DWORD buttons;
    IDataObject *data;
    IDropTarget *delegate;
    WCHAR dest[1400];
} FmTarget;
static HRESULT STDMETHODCALLTYPE fm_query(IDropTarget *self,REFIID iid,void **obj) {
    if(!obj) return E_POINTER;
    *obj=NULL;
    if(!IsEqualIID(iid,&IID_IUnknown)&&!IsEqualIID(iid,&IID_IDropTarget)) return E_NOINTERFACE;
    *obj=self; self->lpVtbl->AddRef(self); return S_OK;
}
static ULONG STDMETHODCALLTYPE fm_addref(IDropTarget *self) {
    return InterlockedIncrement(&((FmTarget*)self)->refs);
}
static ULONG STDMETHODCALLTYPE fm_release(IDropTarget *self) {
    return InterlockedDecrement(&((FmTarget*)self)->refs);
}
static int g_drop_tab_idx = -1;
static void fm_detach_drop(FmTarget *t,int leave) {
    if(g_drop_tab_idx>=0) { g_drop_tab_idx=-1; if(IsWindow(g_fm_hwnd)) InvalidateRect(g_fm_hwnd,NULL,FALSE); }
    if(t->delegate) {
        if(leave) t->delegate->lpVtbl->DragLeave(t->delegate);
        t->delegate->lpVtbl->Release(t->delegate);
        t->delegate=NULL;
    }
    t->dest[0]=0;
}
static HRESULT STDMETHODCALLTYPE fm_leave(IDropTarget *self) {
    FmTarget *t=(FmTarget*)self;
    fm_detach_drop(t,1);
    if(t->data) { t->data->lpVtbl->Release(t->data); t->data=NULL; }
    return S_OK;
}
static int fm_destination(POINTL at,WCHAR *path,int cap) {
    POINT p={at.x,at.y};
    if(!ScreenToClient(g_fm_hwnd,&p)||address_mode) return 0;
    // Cross-tab drag & drop: allow dropping onto any other real-folder tab header!
    for(int ti=0;ti<g_tab_hit_cnt;ti++) {
        int id=g_tab_hits[ti].id;
        if(id>=0&&id<g_tab_cnt&&id!=g_tab_cur&&!g_tabs[id].is_archive&&PtInRect(&g_tab_hits[ti].rc,p)) {
            if(g_drop_tab_idx!=id) { g_drop_tab_idx=id; InvalidateRect(g_fm_hwnd,NULL,FALSE); }
            return utf8_to_wide_ext(g_tabs[id].path,path,cap)>0;
        }
    }
    if(g_drop_tab_idx>=0) { g_drop_tab_idx=-1; InvalidateRect(g_fm_hwnd,NULL,FALSE); }
    if(g_tabs[g_tab_cur].is_archive||!PtInRect(&g_rc_list_area,p)) return 0;
    int n=utf8_to_wide_ext(g_tabs[g_tab_cur].path,path,cap);
    if(!n) return 0;
    int i=(p.y-g_rc_list_area.top+g_tabs[g_tab_cur].scroll_y)/fsc(31);
    if(i<0||i>=g_vis_cnt||!g_rows[g_vis[i]].is_dir) return !fm_dragging;
    if(fm_dragging&&picked[g_vis[i]]) return 0;
    if(path[n-1]!=L'\\') path[n++]=L'\\';
    return MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,g_rows[g_vis[i]].name,-1,path+n,cap-n)>0&&wb_extend(path,cap);
}
static HRESULT STDMETHODCALLTYPE fm_over(IDropTarget *self,DWORD keys,POINTL at,DWORD *effect) {
    FmTarget *t=(FmTarget*)self;
    WCHAR path[1400];
    if(!t->data||!fm_destination(at,path,ARRAYSIZE(path))) {
        fm_detach_drop(t,1); *effect=DROPEFFECT_NONE; return S_OK;
    }
    if(t->delegate&&!wcscmp(t->dest,path))
        return t->delegate->lpVtbl->DragOver(t->delegate,keys,at,effect);
    fm_detach_drop(t,1);
    IShellItem *dir=NULL;
    HRESULT hr=SHCreateItemFromParsingName(path,NULL,&IID_IShellItem,(void**)&dir);
    if(SUCCEEDED(hr)) {
        hr=dir->lpVtbl->BindToHandler(dir,NULL,&BHID_SFUIObject,&IID_IDropTarget,(void**)&t->delegate);
        dir->lpVtbl->Release(dir);
    }
    if(SUCCEEDED(hr)) {
        wcscpy(t->dest,path);
        hr=t->delegate->lpVtbl->DragEnter(t->delegate,t->data,keys|t->buttons,at,effect);
    }
    if(FAILED(hr)) { fm_detach_drop(t,0); *effect=DROPEFFECT_NONE; }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE fm_enter(IDropTarget *self,IDataObject *data,DWORD keys,POINTL at,DWORD *effect) {
    fm_leave(self);
    ((FmTarget*)self)->buttons=keys&(MK_LBUTTON|MK_RBUTTON);
    ((FmTarget*)self)->data=data;
    data->lpVtbl->AddRef(data);
    return fm_over(self,keys,at,effect);
}
static HRESULT STDMETHODCALLTYPE fm_drop(IDropTarget *self,IDataObject *data,DWORD keys,POINTL at,DWORD *effect) {
    FmTarget *t=(FmTarget*)self;
    HRESULT hr=fm_over(self,keys,at,effect);
    if(SUCCEEDED(hr)&&t->delegate&&*effect) {
        hr=t->delegate->lpVtbl->Drop(t->delegate,data,keys,at,effect);
        fm_detach_drop(t,0);
        if(SUCCEEDED(hr)&&!fm_dragging&&IsWindow(g_fm_hwnd)) fm_load_dir(g_tabs[g_tab_cur].path);
    } else *effect=DROPEFFECT_NONE;
    fm_leave(self);
    return hr;
}
static IDropTargetVtbl fm_target_methods={fm_query,fm_addref,fm_release,fm_enter,fm_over,fm_leave,fm_drop};
static FmTarget fm_target={{&fm_target_methods},1};
static int fm_registered;

static IContextMenu3 *fm_popup;
static void fm_more_actions(POINT pt) {
    IContextMenu *menu=NULL;
    if(!pick_count||fm_popup||FAILED(fm_group(&IID_IContextMenu,(void**)&menu))) return;
    HMENU choices=CreatePopupMenu();
    if(choices&&SUCCEEDED(menu->lpVtbl->QueryContextMenu(menu,choices,0,1,0x7fff,CMF_NORMAL|CMF_EXTENDEDVERBS))) {
        menu->lpVtbl->QueryInterface(menu,&IID_IContextMenu3,(void**)&fm_popup);
        int id=TrackPopupMenu(choices,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,g_fm_hwnd,NULL);
        if(fm_popup) { fm_popup->lpVtbl->Release(fm_popup); fm_popup=NULL; }
        if(id>0&&id<=0x7fff) {
            CMINVOKECOMMANDINFO action={sizeof(action)};
            action.fMask=CMIC_MASK_NOASYNC;
            action.hwnd=g_fm_hwnd;
            action.lpVerb=MAKEINTRESOURCEA(id-1);
            action.nShow=SW_SHOWNORMAL;
            if(SUCCEEDED(menu->lpVtbl->InvokeCommand(menu,&action))&&IsWindow(g_fm_hwnd))
                fm_load_dir(g_tabs[g_tab_cur].path);
        }
    }
    if(choices) DestroyMenu(choices);
    menu->lpVtbl->Release(menu);
}
