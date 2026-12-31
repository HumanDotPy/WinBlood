#pragma once
#include <appmodel.h>
#include <shlwapi.h>

// Resolve the registered app on demand, even when a pinned shortcut
// still points at a previous version of its WindowsApps package.
static int package_label(const WCHAR *id,const WCHAR *label) {
    WCHAR path[512];
    if(FAILED(StringCchPrintfW(path,ARRAYSIZE(path),L"shell:AppsFolder\\%ls",id))) return 0;
    IShellItem *app=NULL;
    if(FAILED(SHCreateItemFromParsingName(path,NULL,&IID_IShellItem,(void**)&app))) return 0;
    PWSTR name=NULL;
    int match=SUCCEEDED(IShellItem_GetDisplayName(app,SIGDN_NORMALDISPLAY,&name))&&name&&!_wcsicmp(name,label);
    CoTaskMemFree(name);
    IShellItem_Release(app);
    return match;
}
static int package_link(const WCHAR *target,const WCHAR *label,WCHAR *id,size_t cap) {
    static const WCHAR marker[]=L"\\WindowsApps\\";
    const WCHAR *root=StrStrIW(target,marker);
    if(!root) return 0;
    root+=ARRAYSIZE(marker)-1;
    const WCHAR *end=wcschr(root,L'\\');
    WCHAR full[PACKAGE_FULL_NAME_MAX_LENGTH+1],family[PACKAGE_FAMILY_NAME_MAX_LENGTH+1];
    UINT32 size=ARRAYSIZE(family);
    if(!end||end-root>=ARRAYSIZE(full)) return 0;
    StringCchCopyNW(full,ARRAYSIZE(full),root,end-root);
    if(PackageFamilyNameFromFullName(full,&size,family)!=ERROR_SUCCESS) return 0;
    WCHAR names[2048],*packages[16];
    UINT32 count=ARRAYSIZE(packages),length=ARRAYSIZE(names);
    if(GetPackagesByPackageFamily(family,&count,packages,&length,names)!=ERROR_SUCCESS) return 0;
    id[0]=0;
    for(UINT32 i=0;i<count;i++) {
        PACKAGE_INFO_REFERENCE ref=NULL;
        if(OpenPackageInfoByFullName(packages[i],0,&ref)!=ERROR_SUCCESS) continue;
        PWSTR buffer[512];
        UINT32 bytes=sizeof(buffer),apps=0;
        LONG rc=GetPackageApplicationIds(ref,&bytes,(BYTE*)buffer,&apps);
        ClosePackageInfo(ref);
        if(rc==ERROR_INSUFFICIENT_BUFFER) return 0;
        if(rc!=ERROR_SUCCESS) continue;
        for(UINT32 j=0;j<apps;j++) {
            if(apps>1&&!package_label(buffer[j],label)) continue;
            if(*id&&wcscmp(id,buffer[j])) return 0;
            if(FAILED(StringCchCopyW(id,cap,buffer[j]))) return 0;
        }
    }
    return *id!=0;
}
static HRESULT activate_package(const WCHAR *id) {
    IApplicationActivationManager *manager=NULL;
    HRESULT hr=CoCreateInstance(&CLSID_ApplicationActivationManager,NULL,CLSCTX_LOCAL_SERVER,
        &IID_IApplicationActivationManager,(void**)&manager);
    if(FAILED(hr)) return hr;
    DWORD pid=0;
    CoAllowSetForegroundWindow((IUnknown*)manager,NULL);
    hr=IApplicationActivationManager_ActivateApplication(manager,id,NULL,AO_NONE,&pid);
    IApplicationActivationManager_Release(manager);
    return hr;
}
static HRESULT shell_open(const WCHAR *path) {
    SHELLEXECUTEINFOW op={.cbSize=sizeof(op),.fMask=SEE_MASK_FLAG_NO_UI|SEE_MASK_NOASYNC,
        .lpVerb=L"open",.lpFile=path,.nShow=SW_SHOWNORMAL};
    if(ShellExecuteExW(&op)) return S_OK;
    DWORD error=GetLastError();
    return error?HRESULT_FROM_WIN32(error):E_FAIL;
}
static HRESULT open_shortcut(const WCHAR *path,const WCHAR *label) {
    const WCHAR *ext=wcsrchr(path,L'.');
    if(!ext||_wcsicmp(ext,L".lnk")) return shell_open(path);
    IShellLinkW *link=NULL;
    IPersistFile *file=NULL;
    HRESULT hr=CoCreateInstance(&CLSID_ShellLink,NULL,CLSCTX_INPROC_SERVER,&IID_IShellLinkW,(void**)&link);
    if(FAILED(hr)) return shell_open(path);
    hr=IShellLinkW_QueryInterface(link,&IID_IPersistFile,(void**)&file);
    if(SUCCEEDED(hr)) {
        hr=IPersistFile_Load(file,path,STGM_READ);
        IPersistFile_Release(file);
    }
    WCHAR target[2048]={0},args[8192]={0},dir[2048]={0};
    int show=SW_SHOWNORMAL;
    DWORD flags=0;
    IShellLinkDataList *data=NULL;
    if(SUCCEEDED(hr)) hr=IShellLinkW_GetPath(link,target,ARRAYSIZE(target),NULL,SLGP_RAWPATH);
    if(SUCCEEDED(hr)) hr=IShellLinkW_GetArguments(link,args,ARRAYSIZE(args));
    if(SUCCEEDED(hr)) hr=IShellLinkW_GetWorkingDirectory(link,dir,ARRAYSIZE(dir));
    if(SUCCEEDED(hr)) hr=IShellLinkW_GetShowCmd(link,&show);
    if(SUCCEEDED(hr)) hr=IShellLinkW_QueryInterface(link,&IID_IShellLinkDataList,(void**)&data);
    if(SUCCEEDED(hr)) {
        hr=IShellLinkDataList_GetFlags(data,&flags);
        IShellLinkDataList_Release(data);
    }
    IShellLinkW_Release(link);
    ext=wcsrchr(target,L'.');
    if(FAILED(hr)||!ext||_wcsicmp(ext,L".exe")||target[1]!=L':'||target[2]!=L'\\'||
       flags&(SLDF_RUNAS_USER|SLDF_HAS_DARWINID)||wcschr(target,L'%')||wcschr(dir,L'%')||
       wcslen(args)>=ARRAYSIZE(args)-1) return shell_open(path);
    WCHAR app[256];
    if(!*args&&package_link(target,label,app,ARRAYSIZE(app))) return activate_package(app);
    WCHAR cmd[10300],desktop[80];
    DWORD size;
    if(!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,desktop,sizeof(desktop),&size))
        return HRESULT_FROM_WIN32(GetLastError());
    hr=StringCchPrintfW(cmd,ARRAYSIZE(cmd),L"\"%ls\" %ls",target,args);
    if(FAILED(hr)) return hr;
    STARTUPINFOW si={.cb=sizeof(si),.lpDesktop=desktop,.dwFlags=STARTF_USESHOWWINDOW,.wShowWindow=(WORD)show};
    PROCESS_INFORMATION pi={0};
    if(!CreateProcessW(target,cmd,NULL,NULL,FALSE,0,NULL,*dir?dir:NULL,&si,&pi)) return shell_open(path);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return S_OK;
}
