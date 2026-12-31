// Never retain an icon index across a nested menu loop. Slots are reused.
typedef struct { UINT serial; WCHAR title[128],body[256]; } Banner;
static Banner pending[8];
static int queued,quiet;
static HWND banner;
static UINT next_serial;

static int icon_index(UINT serial) {
    for(int i=0;i<nicons;i++) if(icons[i].serial==serial) return i;
    return -1;
}
static void balloon_event(UINT serial,UINT message) {
    int i=icon_index(serial);
    if(i>=0) notify_click(i,message,(POINT){0,0});
}
static void show_banner(void) {
    if(!queued||!banner||!ndisplays||stopping) return;
    Display *d=&displays[primary];
    int w=px(d,368),gap=px(d,12),lines=px(d,88);
    HDC dc=GetDC(banner);
    if(dc) {
        RECT text={0,0,w-px(d,34),0};
        HGDIOBJ old=SelectObject(dc,d->regular);
        DrawTextW(dc,pending[0].body,-1,&text,DT_CALCRECT|DT_WORDBREAK|DT_NOPREFIX);
        SelectObject(dc,old);
        ReleaseDC(banner,dc);
        if(text.bottom<lines) lines=text.bottom;
    }
    int h=px(d,62)+lines;
    SetWindowPos(banner,HWND_TOPMOST,d->bounds.right-w-gap,d->bounds.bottom-d->h-h-gap,
                 w,h,SWP_SHOWWINDOW|SWP_NOACTIVATE);
    InvalidateRect(banner,NULL,FALSE);
    SetTimer(banner,1,8000,NULL);
    balloon_event(pending[0].serial,NIN_BALLOONSHOW);
}
static void finish_banner(UINT event) {
    if(!queued) return;
    KillTimer(banner,1);
    ShowWindow(banner,SW_HIDE);
    balloon_event(pending[0].serial,event);
    memmove(pending,pending+1,(--queued)*sizeof(Banner));
    ZeroMemory(&pending[queued],sizeof(Banner));
    show_banner();
}
static void cancel_banners(UINT serial) {
    for(int i=queued-1;i>0;i--) if(!serial||pending[i].serial==serial) {
        memmove(pending+i,pending+i+1,(queued-i-1)*sizeof(Banner));
        ZeroMemory(&pending[--queued],sizeof(Banner));
    }
    if(queued&&(!serial||pending[0].serial==serial)) finish_banner(NIN_BALLOONHIDE);
}
static void enqueue_banner(Icon *icon,const TrayWire *data) {
    cancel_banners(icon->serial);
    if(!data->body[0]) return;
    for(int i=0;i<ndisplays;i++) if(displays[i].fullscreen) {
        balloon_event(icon->serial,NIN_BALLOONHIDE);
        return;
    }
    if(quiet||!ndisplays||!IsWindowVisible(displays[primary].rail)||queued>=ARRAYSIZE(pending)||
        (queued&&(data->flags&NIF_REALTIME))) {
        balloon_event(icon->serial,NIN_BALLOONHIDE);
        return;
    }
    Banner *item=&pending[queued++];
    item->serial=icon->serial;
    wcscpy(item->title,data->title[0]?data->title:icon->tip[0]?icon->tip:L"Notification");
    wcscpy(item->body,data->body);
    if(queued==1) show_banner();
}
static LRESULT CALLBACK banner_proc(HWND h,UINT m,WPARAM w,LPARAM l) {
    if(m==WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if(m==WM_TIMER&&w==1) { finish_banner(NIN_BALLOONTIMEOUT); return 0; }
    if(m==WM_RBUTTONUP||m==WM_CLOSE) { finish_banner(NIN_BALLOONHIDE); return 0; }
    if(m==WM_LBUTTONUP&&ndisplays) {
        RECT r; GetClientRect(h,&r);
        int close=GET_X_LPARAM(l)>r.right-px(&displays[primary],42)&&GET_Y_LPARAM(l)<px(&displays[primary],42);
        finish_banner(close?NIN_BALLOONHIDE:NIN_BALLOONUSERCLICK);
        return 0;
    }
    if(m==WM_PAINT||m==WM_PRINTCLIENT||m==WM_PRINT) {
        PAINTSTRUCT ps;
        HDC dc=m==WM_PAINT?BeginPaint(h,&ps):(HDC)w;
        RECT r; GetClientRect(h,&r);
        fill(dc,r,wb.surface);
        if(ndisplays&&queued) {
            Display *d=&displays[primary];
            SetBkMode(dc,TRANSPARENT);
            fill(dc,(RECT){0,0,px(d,4),r.bottom},wb.accent);
            label(dc,d->strong,(RECT){px(d,18),0,r.right-px(d,45),px(d,43)},wb.text,pending[0].title,DT_LEFT);
            wb_symbol(dc,d->symbol,(RECT){r.right-px(d,44),0,r.right,px(d,43)},0xe711,wb.muted);
            RECT body={px(d,18),px(d,44),r.right-px(d,16),r.bottom-px(d,10)};
            HGDIOBJ previous=SelectObject(dc,d->regular);
            SetTextColor(dc,wb.text);
            DrawTextW(dc,pending[0].body,-1,&body,DT_WORDBREAK|DT_END_ELLIPSIS|DT_NOPREFIX);
            SelectObject(dc,previous);
        }
        if(m==WM_PAINT) EndPaint(h,&ps);
        return 0;
    }
    return DefWindowProcW(h,m,w,l);
}

static void tray_menu(Display *d,POINT pt,int context) {
    HMENU menu=CreatePopupMenu();
    int count=nicons;
    UINT serials[MAX_ICONS];
    for(int i=0;i<count;i++) {
        serials[i]=icons[i].serial;
        WCHAR item[180];
        swprintf(item,180,L"%ls%ls",icons[i].tip[0]?icons[i].tip:L"Tray application",
            icons[i].state&NIS_HIDDEN?L"   (hidden)":L"");
        AppendMenuW(menu,MF_STRING,i+1,item);
    }
    if(!count) AppendMenuW(menu,MF_GRAYED,0,L"No tray applications");
    SetForegroundWindow(d->rail);
    int pick=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON|TPM_BOTTOMALIGN,pt.x,pt.y,0,d->rail,NULL);
    DestroyMenu(menu);
    if(pick>0&&pick<=count) {
        int i=icon_index(serials[pick-1]);
        if(i>=0) {
            if(context==2&&icons[i].version>=NOTIFYICON_VERSION) notify_click(i,NIN_KEYSELECT,pt);
            else {
                notify_click(i,context==1?WM_RBUTTONDOWN:WM_LBUTTONDOWN,pt);
                i=icon_index(serials[pick-1]);
                if(i>=0) notify_click(i,context==1?WM_RBUTTONUP:WM_LBUTTONUP,pt);
            }
        }
    }
}
