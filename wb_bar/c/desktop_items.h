// Grid coordinates are relative to the destination monitor, in DPI-scaled cells.
typedef struct { WCHAR device[CCHDEVICENAME]; int col,row; } Slot;
static int chosen=-1,pressed=-1;
static POINT down;
static const WCHAR layout_key[]=L"Software\\WinBlood\\DesktopPositions";
static void invalidate_items(void) {
    for(int i=0;i<ndisplays;i++) InvalidateRect(displays[i].desk,NULL,FALSE);
}
static int slot_rect(int display,int col,int row,RECT *rect) {
    if(display<0||display>=ndisplays||col<0||row<0||col>512||row>512) return 0;
    Display *d=&displays[display];
    int x=px(d,12+col*110),y=px(d,12+row*90);
    int right=x+px(d,106),bottom=y+px(d,85);
    if(bottom>d->bounds.bottom-d->bounds.top-d->h||
        right>d->bounds.right-d->bounds.left-(row==0?px(d,300):0)) return 0;
    *rect=(RECT){x,y,right,bottom};
    return 1;
}
static int item_at(int display,POINT pt) {
    for(int i=0;i<nshortcuts;i++)
        if(shortcuts[i].display==display&&PtInRect(&shortcuts[i].rect,pt)) return i;
    return -1;
}
static int place_item(int index,int display,int col,int row,int swap) {
    RECT rect;
    if(!slot_rect(display,col,row,&rect)) return 0;
    Shortcut *s=&shortcuts[index];
    int other=item_at(display,(POINT){rect.left,rect.top});
    if(other==index) return 1;
    if(other>=0) {
        if(!swap||s->display<0) return 0;
        Shortcut *t=&shortcuts[other];
        t->display=s->display; t->rect=s->rect; t->col=s->col; t->row=s->row;
    }
    s->display=display; s->rect=rect; s->col=col; s->row=row;
    if(swap&&!testing) {
        HKEY key;
        if(RegCreateKeyExW(HKEY_CURRENT_USER,layout_key,0,NULL,0,KEY_SET_VALUE,NULL,&key,NULL)!=ERROR_SUCCESS) return 0;
        int items[]={index,other},ok=1;
        for(int j=0;j<2&&items[j]>=0;j++) {
            Shortcut *t=&shortcuts[items[j]];
            Slot slot={0};
            wcscpy(slot.device,displays[t->display].device);
            slot.col=t->col; slot.row=t->row;
            if(RegSetValueExW(key,t->file,0,REG_BINARY,(const BYTE*)&slot,sizeof(slot))) ok=0;
        }
        RegCloseKey(key);
        if(!ok) return 0;
    }
    return 1;
}
static void layout_items(void) {
    chosen=pressed=-1;
    HKEY key=NULL;
    if(!testing) RegOpenKeyExW(HKEY_CURRENT_USER,layout_key,0,KEY_QUERY_VALUE,&key);
    for(int i=0;i<nshortcuts;i++) {
        shortcuts[i].display=-1;
        SetRectEmpty(&shortcuts[i].rect);
    }
    if(key) {
        for(int i=0;i<nshortcuts;i++) {
            Slot slot={0}; DWORD bytes=sizeof(slot),type=0;
            if(RegQueryValueExW(key,shortcuts[i].file,NULL,&type,(BYTE*)&slot,&bytes)||
                type!=REG_BINARY||bytes!=sizeof(slot)||slot.device[CCHDEVICENAME-1]) continue;
            for(int d=0;d<ndisplays;d++) if(!wcscmp(slot.device,displays[d].device)) {
                place_item(i,d,slot.col,slot.row,0); break;
            }
        }
        RegCloseKey(key);
    }
    int item=0;
    for(int m=0;m<ndisplays&&item<nshortcuts;m++) {
        int d=(primary+m)%ndisplays;
        Display *screen=&displays[d];
        int cols=(screen->bounds.right-screen->bounds.left)/px(screen,110)+1;
        int rows=(screen->bounds.bottom-screen->bounds.top)/px(screen,90)+1;
        for(int c=0;c<cols;c++) for(int r=0;r<rows;r++) {
            while(item<nshortcuts&&shortcuts[item].display>=0) item++;
            if(item>=nshortcuts) break;
            if(place_item(item,d,c,r,0)) item++;
        }
    }
    invalidate_items();
}
static void open_item(HWND h,int index,int properties) {
    if(index<0||index>=nshortcuts) return;
    WCHAR file[1024]; wcscpy(file,shortcuts[index].file);
    DWORD attrs=GetFileAttributesW(file);
    if(properties) {
        SHELLEXECUTEINFOW op={.cbSize=sizeof(op),.fMask=SEE_MASK_INVOKEIDLIST,
            .hwnd=h,.lpVerb=L"properties",.lpFile=file,.nShow=SW_SHOWNORMAL};
        if(!ShellExecuteExW(&op)) MessageBeep(MB_ICONWARNING);
    } else if(attrs!=INVALID_FILE_ATTRIBUTES&&(attrs&FILE_ATTRIBUTE_DIRECTORY)) {
        WCHAR path[MAX_PATH],args[1030];
        swprintf(args,1030,L"\"%ls\"",file);
        if(!wb_neighbor(path,L"wb-files.exe")||!spawn(path,args)) MessageBeep(MB_ICONWARNING);
    } else if((INT_PTR)ShellExecuteW(h,L"open",file,NULL,NULL,SW_SHOWNORMAL)<=32) MessageBeep(MB_ICONWARNING);
}
static void select_item(int index) {
    chosen=index;
    invalidate_items();
}
static void item_key(HWND h,int display,WPARAM key) {
    if(key==VK_ESCAPE) { select_item(-1); return; }
    if(key==VK_F5) { refresh_desktop(); return; }
    if(key==VK_RETURN) { open_item(h,chosen,GetKeyState(VK_MENU)<0); return; }
    if(key<VK_LEFT||key>VK_DOWN) return;
    int best=-1,score=INT_MAX;
    for(int i=0;i<nshortcuts;i++) {
        Shortcut *s=&shortcuts[i];
        if(s->display!=display) continue;
        if(chosen<0) { best=i; break; }
        int x=s->col-shortcuts[chosen].col,y=s->row-shortcuts[chosen].row;
        int along=key==VK_LEFT?-x:key==VK_RIGHT?x:key==VK_UP?-y:y;
        int across=abs(key==VK_LEFT||key==VK_RIGHT?y:x);
        if(along>0&&along+across*1024<score) { best=i; score=along+across*1024; }
    }
    if(best>=0) select_item(best);
}
static void item_mouse(HWND h,Display *d,POINT pt,UINT msg) {
    int index=item_at((int)(d-displays),pt);
    POINT screen=pt; ClientToScreen(h,&screen);
    if(msg==WM_LBUTTONUP) {
        int item=pressed;
        if(GetCapture()==h) ReleaseCapture();
        if(item<0||(abs(screen.x-down.x)<GetSystemMetrics(SM_CXDRAG)&&abs(screen.y-down.y)<GetSystemMetrics(SM_CYDRAG))) return;
        for(int i=0;i<ndisplays;i++) if(PtInRect(&displays[i].bounds,screen)) {
            Display *dest=&displays[i];
            ScreenToClient(dest->desk,&screen);
            if(!place_item(item,i,screen.x/px(dest,110),screen.y/px(dest,90),1)) MessageBeep(MB_ICONWARNING);
            invalidate_items();
            break;
        }
        return;
    }
    if(IsWindowVisible(start)) ShowWindow(start,SW_HIDE);
    SetForegroundWindow(h); SetFocus(h);
    select_item(index);
    if(msg==WM_LBUTTONDOWN&&index>=0) { down=screen; pressed=index; SetCapture(h); }
    if(msg==WM_LBUTTONDBLCLK) open_item(h,index,0);
    if(msg==WM_RBUTTONUP) {
        if(index<0) { quick_menu(d,screen); return; }
        HMENU menu=CreatePopupMenu();
        AppendMenuW(menu,MF_STRING,1,L"Open\tEnter");
        AppendMenuW(menu,MF_STRING,2,L"Properties\tAlt+Enter");
        int action=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,screen.x,screen.y,0,h,NULL);
        DestroyMenu(menu);
        if(action&&chosen==index) open_item(h,index,action==2);
    }
}
