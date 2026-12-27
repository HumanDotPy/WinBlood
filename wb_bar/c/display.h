#pragma once
// Display changes run in a separate wb-bar process. The shell keeps serving
// input even during a driver mode switch or a confirmation timeout.
static int same_mode(const DEVMODEW *a,const DEVMODEW *b) {
    return a->dmPelsWidth==b->dmPelsWidth&&a->dmPelsHeight==b->dmPelsHeight&&
           a->dmDisplayFrequency==b->dmDisplayFrequency&&a->dmDisplayOrientation==b->dmDisplayOrientation;
}
static int matches_current(PCWSTR device,const DEVMODEW *mode) {
    DEVMODEW now={.dmSize=sizeof(now)};
    return EnumDisplaySettingsW(device,ENUM_CURRENT_SETTINGS,&now)&&same_mode(&now,mode);
}
static int keep_display(void) {
    HWND box=CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"",WS_OVERLAPPED|WS_CAPTION|SS_CENTER,
        (GetSystemMetrics(SM_CXSCREEN)-460)/2,(GetSystemMetrics(SM_CYSCREEN)-150)/2,460,150,NULL,NULL,NULL,NULL);
    if(!box) return 0;
    HWND yes=CreateWindowW(L"BUTTON",L"Keep changes",WS_CHILD|WS_VISIBLE,50,58,160,36,box,NULL,NULL,NULL);
    HWND no=CreateWindowW(L"BUTTON",L"Revert",WS_CHILD|WS_VISIBLE,240,58,160,36,box,NULL,NULL,NULL);
    int keep=0;
    if(yes&&no) {
        ShowWindow(box,SW_SHOW);
        ULONGLONG end=GetTickCount64()+15000;
        while(IsWindow(box)&&GetTickCount64()<end) {
            WCHAR text[100];
            swprintf(text,100,L"Keep this display mode? Reverting in %lld seconds.",((LONGLONG)end-(LONGLONG)GetTickCount64()+999)/1000);
            SetWindowTextW(box,text);
            MSG msg;
            while(PeekMessageW(&msg,NULL,0,0,PM_REMOVE)) {
                if(msg.message==WM_KEYDOWN&&msg.wParam==VK_ESCAPE) goto done;
                if(msg.message==WM_LBUTTONUP&&(msg.hwnd==yes||msg.hwnd==no)) {
                    POINT p={GET_X_LPARAM(msg.lParam),GET_Y_LPARAM(msg.lParam)};
                    RECT r;GetClientRect(msg.hwnd,&r);
                    if(GetCapture()==yes&&msg.hwnd==yes&&PtInRect(&r,p)&&GetTickCount64()<end) keep=1;
                    goto done;
                }
                TranslateMessage(&msg);DispatchMessageW(&msg);
                if(GetTickCount64()>=end) goto done;
            }
            MsgWaitForMultipleObjects(0,NULL,FALSE,200,QS_ALLINPUT);
        }
    }
done:
    DestroyWindow(box);
    return keep;
}
static int display_apply(PCWSTR device,DEVMODEW *before,DEVMODEW *next,int (*confirm)(void)) {
    next->dmFields=DM_PELSWIDTH|DM_PELSHEIGHT|DM_DISPLAYFREQUENCY|DM_BITSPERPEL;
    if(!matches_current(device,before)||ChangeDisplaySettingsExW(device,next,NULL,CDS_TEST,NULL)!=DISP_CHANGE_SUCCESSFUL||
       ChangeDisplaySettingsExW(device,next,NULL,CDS_FULLSCREEN,NULL)!=DISP_CHANGE_SUCCESSFUL) return 1;
    int valid=matches_current(device,next);
    int keep=valid&&confirm();
    if(keep&&matches_current(device,next)&&ChangeDisplaySettingsExW(device,next,NULL,CDS_UPDATEREGISTRY,NULL)==DISP_CHANGE_SUCCESSFUL&&matches_current(device,next)) return 0;
    before->dmFields=next->dmFields;
    if(ChangeDisplaySettingsExW(device,before,NULL,0,NULL)!=DISP_CHANGE_SUCCESSFUL||!matches_current(device,before)) return 2;
    return !valid||keep;
}
int32_t wb_bar_display_modes(uint8_t probe) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWND owner=CreateWindowW(L"STATIC",L"WinBlood Display",WS_POPUP,0,0,1,1,NULL,NULL,NULL,NULL);
    if(!owner) return 1;
    POINT p;GetCursorPos(&p);
    HMENU menu=CreatePopupMenu();
    DISPLAY_DEVICEW dev={.cb=sizeof(dev)};
    WCHAR names[16][32];
    int count=0;
    for(int i=0;count<16&&EnumDisplayDevicesW(NULL,i,&dev,0);i++) {
        if(!(dev.StateFlags&DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        wcscpy(names[count],dev.DeviceName);
        DEVMODEW current={.dmSize=sizeof(current)};
        WCHAR label[200];
        if(!EnumDisplaySettingsW(dev.DeviceName,ENUM_CURRENT_SETTINGS,&current)) continue;
        swprintf(label,ARRAYSIZE(label),L"%ls  ·  %lu × %lu  ·  %lu Hz%ls",dev.DeviceName,current.dmPelsWidth,current.dmPelsHeight,
            current.dmDisplayFrequency,dev.StateFlags&DISPLAY_DEVICE_PRIMARY_DEVICE?L"  ·  Primary":L"");
        AppendMenuW(menu,MF_STRING,++count,label);
    }
    if(!probe) SetForegroundWindow(owner);
    int choice=probe?1:TrackPopupMenu(menu,TPM_RETURNCMD,p.x,p.y,0,owner,NULL);
    DestroyMenu(menu);
    int rc=0;
    if(choice&&count) {
        PCWSTR device=names[choice-1];
        DEVMODEW before={.dmSize=sizeof(before)},mode={.dmSize=sizeof(mode)};
        DWORD ids[512];int n=0;
        if(!EnumDisplaySettingsW(device,ENUM_CURRENT_SETTINGS,&before)) rc=1;
        menu=CreatePopupMenu();
        for(DWORD j=0;!rc&&n<512&&EnumDisplaySettingsW(device,j,&mode);j++) {
            if(mode.dmBitsPerPel!=before.dmBitsPerPel||mode.dmDisplayOrientation!=before.dmDisplayOrientation||
               mode.dmDisplayFlags&DM_INTERLACED||mode.dmPelsWidth<800||mode.dmPelsHeight<600) continue;
            WCHAR label[96];
            swprintf(label,96,L"%lu × %lu    %lu Hz",mode.dmPelsWidth,mode.dmPelsHeight,mode.dmDisplayFrequency);
            ids[n]=j;
            AppendMenuW(menu,MF_STRING|(same_mode(&mode,&before)?MF_CHECKED:0),++n,label);
        }
        if(!n||!matches_current(device,&before)) rc=1;
        int pick=probe||rc?0:TrackPopupMenu(menu,TPM_RETURNCMD,p.x,p.y,0,owner,NULL);
        DestroyMenu(menu);
        if(pick>0&&pick<=n) {
            if(!EnumDisplaySettingsW(device,ids[pick-1],&mode)) rc=1;
            else if(!same_mode(&mode,&before)) rc=display_apply(device,&before,&mode,keep_display);
        }
    } else if(!count) rc=1;
    if(rc&&!probe) MessageBoxW(NULL,rc==2?L"Could not restore the previous mode. Check Windows display settings.":L"Display mode unavailable or could not be saved.",L"WinBlood Display",MB_ICONWARNING);
    DestroyWindow(owner);
    return rc;
}
