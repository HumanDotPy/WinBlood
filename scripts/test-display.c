// No display settings imports. Simulate the monitor and driver, including failure paths.
#include "../wb_native/c/theme.h"
#include <windowsx.h>
#include <stdio.h>
static DEVMODEW current;
static DWORD flags[8];
static int calls,fail_at,answer;
static int confirm(void) { return answer; }
static BOOL WINAPI read_mode(PCWSTR name,DWORD i,DEVMODEW *out) { *out=current;return TRUE; }
static LONG WINAPI apply_mode(PCWSTR name,DEVMODEW *mode,HWND h,DWORD flag,LPVOID param) {
    flags[calls++]=flag;
    if(calls==fail_at) return DISP_CHANGE_FAILED;
    if(flag!=CDS_TEST) current=*mode;
    return DISP_CHANGE_SUCCESSFUL;
}
#define EnumDisplaySettingsW read_mode
#define ChangeDisplaySettingsExW apply_mode
#include "../wb_bar/c/display.h"
int main(void) {
    DEVMODEW before={.dmSize=sizeof(before),.dmPelsWidth=1920,.dmPelsHeight=1080,.dmDisplayFrequency=60};
    DEVMODEW after=before;after.dmDisplayFrequency=120;
    for(int dpi=96;dpi<=192;dpi+=24) {
        if(wb_layout_dpi(3840,2160,dpi,1080,540)!=dpi) return 1;
        int fitted=wb_layout_dpi(1366,728,dpi,1080,540);
        if(fitted*1080>1366*96||fitted*540>728*96||fitted>dpi) return 2;
    }
    for(int i=0;i<5;i++) {
        current=before;calls=0;answer=i!=0;fail_at=i>1?i-1:0;
        int rc=display_apply(L"Fixture",&before,&after,confirm);
        if(flags[0]!=CDS_TEST||(i>1)!=(rc!=0)) return 3;
        if(i==1) {
            if(calls!=3||flags[1]!=CDS_FULLSCREEN||flags[2]!=CDS_UPDATEREGISTRY||!same_mode(&current,&after)) return 4;
        } else if(!same_mode(&current,&before)) return 5;
        if(!answer&&(calls!=3||flags[2])) return 6;
    }
    puts("DPI fit, temporary display modes, confirmation and rollback passed");
    return 0;
}
