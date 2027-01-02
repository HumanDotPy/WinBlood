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

static int save_link(const WCHAR *path,const WCHAR *target,const WCHAR *args,const WCHAR *dir) {
    IShellLinkW *link=NULL;
    IPersistFile *file=NULL;
    if(FAILED(CoCreateInstance(&CLSID_ShellLink,NULL,CLSCTX_INPROC_SERVER,&IID_IShellLinkW,(void**)&link))) return 0;
    int ok=SUCCEEDED(IShellLinkW_SetPath(link,target))&&
           SUCCEEDED(IShellLinkW_SetArguments(link,args))&&
           SUCCEEDED(IShellLinkW_SetWorkingDirectory(link,dir))&&
           SUCCEEDED(IShellLinkW_QueryInterface(link,&IID_IPersistFile,(void**)&file))&&
           SUCCEEDED(IPersistFile_Save(file,path,TRUE));
    if(file) IPersistFile_Release(file);
    IShellLinkW_Release(link);
    return ok;
}

static int audit_installed_agent_shortcuts(void) {
    WCHAR appdata[MAX_PATH]={0};
    if(!GetEnvironmentVariableW(L"APPDATA",appdata,MAX_PATH)) return 1;
    static const struct { const WCHAR *rel; const WCHAR *label; } probes[]={
        {L"Antigravity.lnk",L"Antigravity"},
        {L"DeepSeek Harness.lnk",L"DeepSeek Harness"},
        {L"OpenCode.lnk",L"OpenCode"},
        {L"Thoth Terminal.lnk",L"Thoth Terminal"},
        {L"WinBlood Trial\\Codex CLI.lnk",L"Codex CLI"},
        {L"WinBlood Trial\\OpenCode CLI.lnk",L"OpenCode CLI"},
    };
    int found=0;
    for(size_t i=0;i<ARRAYSIZE(probes);i++) {
        WCHAR full[MAX_PATH*2];
        if(FAILED(StringCchPrintfW(full,ARRAYSIZE(full),L"%ls\\Microsoft\\Windows\\Start Menu\\Programs\\%ls",
            appdata,probes[i].rel))) continue;
        if(GetFileAttributesW(full)==INVALID_FILE_ATTRIBUTES) continue;
        found++;
        WCHAR target[2048]={0},args[8192]={0},dir[2048]={0},app[256]={0};
        int show=0;
        int plan=resolve_shortcut_plan(full,probes[i].label,target,ARRAYSIZE(target),
            args,ARRAYSIZE(args),dir,ARRAYSIZE(dir),&show,app,ARRAYSIZE(app));
        if(plan==1) {
            if(GetFileAttributesW(target)==INVALID_FILE_ATTRIBUTES) {
                fwprintf(stderr,L"Agent shortcut target missing: %ls -> %ls\n",probes[i].label,target);
                return 0;
            }
            wprintf(L"Agent dry-run OK [CreateProcessW]: %ls -> %ls\n",probes[i].label,target);
        } else if(plan==2) {
            wprintf(L"Agent dry-run OK [ActivatePackage]: %ls -> %ls\n",probes[i].label,app);
        } else {
            fwprintf(stderr,L"Agent shortcut fell back to ShellExecute: %ls\n",probes[i].label);
            return 0;
        }
    }
    printf("Audited %d installed coding-agent shortcuts (dry-run, no launch).\n",found);
    return 1;
}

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
    WCHAR exe[MAX_PATH],args[512],path[MAX_PATH],env_path[MAX_PATH],temp[MAX_PATH];
    if(!GetModuleFileNameW(NULL,exe,MAX_PATH)||!GetSystemDirectoryW(dir,MAX_PATH)||
       !GetTempPathW(MAX_PATH,temp)||
       FAILED(StringCchPrintfW(path,MAX_PATH,L"%ls%ls.lnk",temp,name))||
       FAILED(StringCchPrintfW(env_path,MAX_PATH,L"%ls%ls_env.lnk",temp,name))||
       GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES) return 4;
    swprintf(args,512,L"\"%ls\" \"%ls\"",name,dir);
    if(!save_link(path,exe,args,dir)) return 5;
    HRESULT result=open_shortcut(path,name);
    int ok=SUCCEEDED(result)&&WaitForSingleObject(event,10000)==WAIT_OBJECT_0;
    DeleteFileW(path);
    if(!ok) { OleUninitialize(); return 6; }

    // Also verify %VAR% expansion on target & working directory stays desktop-local.
    SetEnvironmentVariableW(L"WB_LAUNCH_TEST_EXE",exe);
    if(!save_link(env_path,L"%WB_LAUNCH_TEST_EXE%",args,L"%SystemRoot%\\System32")) {
        OleUninitialize(); return 7;
    }
    result=open_shortcut(env_path,name);
    ok=SUCCEEDED(result)&&WaitForSingleObject(event,10000)==WAIT_OBJECT_0;
    DeleteFileW(env_path);
    if(!ok) { OleUninitialize(); return 8; }

    // Verify shell:AppsFolder\<AUMID> routes to direct package activation (plan 2).
    WCHAR app[256]={0};
    if(resolve_shortcut_plan(L"shell:AppsFolder\\Example.App_1234!App",L"Example",
        NULL,0,NULL,0,NULL,0,NULL,app,ARRAYSIZE(app))!=2||
       wcscmp(app,L"Example.App_1234!App")) {
        OleUninitialize(); return 9;
    }
    if(!audit_installed_agent_shortcuts()) { OleUninitialize(); return 10; }
    OleUninitialize();
    puts("Shortcut preserved arguments, %VAR% expansion, working directory and private desktop.");
    return 0;
}
