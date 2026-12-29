// Launch this test binary through a real .lnk on a private desktop. Check
// arguments, working directory and inherited desktop without switching input.
#define COBJMACROS
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <shlobj.h>
#include <strsafe.h>
#include <stdio.h>
#include "../wb_bar/c/desktop_launch.h"
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"uuid.lib")
#pragma comment(lib,"shlwapi.lib")
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"user32.lib")

int wmain(int argc,WCHAR **argv) {
    WCHAR dir[MAX_PATH],name[96],key[120];
    DWORD size=0;
    if(argc==3) {
        if(!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,name,sizeof(name),&size)||
           wcscmp(name,argv[1])||!GetCurrentDirectoryW(MAX_PATH,dir)||_wcsicmp(dir,argv[2])) return 1;
        swprintf(key,120,L"Local\\%ls",name);
        HANDLE event=OpenEventW(EVENT_MODIFY_STATE,FALSE,key);
        return event&&SetEvent(event)?0:2;
    }
    swprintf(name,96,L"WinBlood Launch %lu",GetCurrentProcessId());
    swprintf(key,120,L"Local\\%ls",name);
    HANDLE event=CreateEventW(NULL,FALSE,FALSE,key);
    HDESK d=CreateDesktopW(name,NULL,NULL,0,GENERIC_ALL,NULL);
    if(!event||!d||!SetThreadDesktop(d)||FAILED(OleInitialize(NULL))) return 3;
    WCHAR exe[MAX_PATH],args[512],path[MAX_PATH],temp[MAX_PATH];
    if(!GetModuleFileNameW(NULL,exe,MAX_PATH)||!GetSystemDirectoryW(dir,MAX_PATH)||
       !GetTempPathW(MAX_PATH,temp)||FAILED(StringCchPrintfW(path,MAX_PATH,L"%ls%ls.lnk",temp,name))||
       GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES) return 4;
    swprintf(args,512,L"\"%ls\" \"%ls\"",name,dir);
    IShellLinkW *link=NULL;
    IPersistFile *file=NULL;
    if(FAILED(CoCreateInstance(&CLSID_ShellLink,NULL,CLSCTX_INPROC_SERVER,&IID_IShellLinkW,(void**)&link))||
       FAILED(IShellLinkW_SetPath(link,exe))||FAILED(IShellLinkW_SetArguments(link,args))||
       FAILED(IShellLinkW_SetWorkingDirectory(link,dir))||
       FAILED(IShellLinkW_QueryInterface(link,&IID_IPersistFile,(void**)&file))||
       FAILED(IPersistFile_Save(file,path,TRUE))) return 5;
    IPersistFile_Release(file);
    IShellLinkW_Release(link);
    HRESULT result=open_shortcut(path,name);
    int ok=SUCCEEDED(result)&&WaitForSingleObject(event,10000)==WAIT_OBJECT_0;
    DeleteFileW(path);
    OleUninitialize();
    if(!ok) return 6;
    puts("Shortcut preserved arguments, working directory and private desktop.");
    return 0;
}
