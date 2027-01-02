#define COBJMACROS
#include <windows.h>
#include <shlobj.h>
#include <strsafe.h>
#include <stdio.h>
#include <stdlib.h>
#include "../wb_bar/c/desktop_apps.h"
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"uuid.lib")
int wmain(int argc,WCHAR **argv){
    if(registered_id(L"")||registered_id(L"cmd.exe")||registered_id(L"shell:AppsFolder\\bad!value")||
       !registered_id(L"Microsoft.WindowsCalculator_8wekyb3d8bbwe!App")) return 1;
    if(FAILED(CoInitializeEx(NULL,COINIT_APARTMENTTHREADED))) return 2;
    AppCatalog *apps=calloc(1,sizeof(*apps));
    if(!apps) return 3;
    ULONGLONG start=GetTickCount64();
    HRESULT hr=enumerate_applications(apps);
    printf("AppsFolder hr=%08lx count=%u elapsed=%llums\n",hr,apps->count,GetTickCount64()-start);
    int missing=0;
    for(int n=1;n<argc;n++){
        UINT i=0;
        for(;i<apps->count;i++) if(!_wcsicmp(apps->items[i].id,argv[n])) break;
        if(i==apps->count) missing++;
        printf("%ls %s\n",argv[n],i==apps->count?"missing":"found");
    }
    free(apps);
    CoUninitialize();
    return FAILED(hr)||missing?4:0;
}
