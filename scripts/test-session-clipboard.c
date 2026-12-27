// Use an independent window station, which has its own Windows clipboard.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include "../wb_bar/c/desktop_util.h"
static int testing;
static HWND control;
static struct { HWND rail; } *current;
#include "../wb_bar/c/desktop_clipboard.h"

int main(void) {
    HWINSTA original=GetProcessWindowStation();
    WCHAR name[96];
    DWORD size;
    if(!GetUserObjectInformationW(original,UOI_NAME,name,sizeof(name),&size)) return 1;
    if(_wcsicmp(name,L"WinSta0")) {
        puts("Skipping private clipboard test on noninteractive station.");
        return 0;
    }
    SetLastError(0);
    HWINSTA station=CreateWindowStationW(NULL,0,WINSTA_ALL_ACCESS,NULL);
    if(!station||GetLastError()==ERROR_ALREADY_EXISTS||station==original||
       !SetProcessWindowStation(station)||GetProcessWindowStation()!=station) return 1;
    if(!GetUserObjectInformationW(station,UOI_NAME,name,sizeof(name),&size)||!_wcsicmp(name,L"WinSta0")) return 1;
    HDESK desktop=CreateDesktopW(L"Clip",NULL,NULL,0,GENERIC_ALL,NULL);
    if(!desktop||!SetThreadDesktop(desktop)||GetProcessWindowStation()!=station) return 2;
    control=CreateWindowW(L"STATIC",L"receiver",WS_POPUP,0,0,1,1,NULL,NULL,NULL,NULL);
    HWND owner=CreateWindowW(L"STATIC",L"source",WS_POPUP,0,0,1,1,NULL,NULL,NULL,NULL);
    if(!owner||!control||GetProcessWindowStation()!=station) return 3;
    if(CountClipboardFormats()) {
        puts("Skipping private clipboard test because the service clipboard is occupied.");
        return 0;
    }
    const char sample[]="Alpha\n\xc3\xa9";
    char out[128];
    if(!OpenClipboard(owner)||!EmptyClipboard()||
       !SetClipboardData(CF_UNICODETEXT,clip_text(sample,sizeof(sample)-1))||!CloseClipboard()) return 4;
    if(wb_bar_clip_read(out,sizeof(out))) return 5;
    listening=AddClipboardFormatListener(control);
    if(wb_bar_clip_read(out,sizeof(out))!=sizeof(sample)-1||memcmp(out,sample,sizeof(sample)-1)) return 6;
    clip_sequence=GetClipboardSequenceNumber();
    if(!OpenClipboard(owner)||!SetClipboardData(RegisterClipboardFormatW(
       L"ExcludeClipboardContentFromMonitorProcessing"),GlobalAlloc(GHND,4))||!CloseClipboard()) return 7;
    if(wb_bar_clip_read(out,sizeof(out))) return 8;
    if(!wb_bar_clip_copy("stale",5)) return 9;
    clip_sequence=GetClipboardSequenceNumber();
    if(wb_bar_clip_copy("restore",7)||!OpenClipboard(owner)) return 10;
    HANDLE data=GetClipboardData(CF_UNICODETEXT);
    WCHAR *s=data?GlobalLock(data):NULL;
    if(!s||wcscmp(s,L"restore")) return 11;
    GlobalUnlock(data); CloseClipboard();
    if(wb_bar_clip_read(out,sizeof(out))) return 12;
    if(GetClipboardOwner()!=control||!OpenClipboard(control)||!EmptyClipboard()||!CloseClipboard()) return 13;
    stop_clips();
    puts("Private clipboard: opt-in, Unicode, exclusion, stale selection, copy-back and self exclusion passed.");
    return 0;
}
