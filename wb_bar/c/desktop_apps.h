#pragma once
#include <appmodel.h>
#include <shlwapi.h>

// Enumerate only applications published by the current user's shell folder.
// Its parsing name is an AUMID for packaged apps, a path or desktop ID otherwise.
typedef struct { WCHAR name[128], id[256]; } RegisteredApplication;
typedef struct { UINT count; RegisteredApplication items[1024]; } AppCatalog;

static int registered_id(const WCHAR *id) {
    if(!id||!*id||wcslen(id)>=256||wcspbrk(id,L"\"\\/\r\n")) return 0;
    UINT32 f=PACKAGE_FAMILY_NAME_MAX_LENGTH+1,r=APPLICATION_USER_MODEL_ID_MAX_LENGTH+1;
    WCHAR family[PACKAGE_FAMILY_NAME_MAX_LENGTH+1],relative[APPLICATION_USER_MODEL_ID_MAX_LENGTH+1];
    return ParseApplicationUserModelId(id,&f,family,&r,relative)==ERROR_SUCCESS&&*family&&*relative;
}

static HRESULT enumerate_applications(AppCatalog *result) {
    IShellItem *folder=NULL;
    IEnumShellItems *list=NULL;
    HRESULT hr=SHGetKnownFolderItem(&FOLDERID_AppsFolder,KF_FLAG_DEFAULT,NULL,&IID_IShellItem,(void**)&folder);
    if(FAILED(hr)) return hr;
    hr=IShellItem_BindToHandler(folder,NULL,&BHID_EnumItems,&IID_IEnumShellItems,(void**)&list);
    IShellItem_Release(folder);
    if(FAILED(hr)) return hr;
    result->count=0;
    while(result->count<ARRAYSIZE(result->items)) {
        IShellItem *app=NULL;
        hr=IEnumShellItems_Next(list,1,&app,NULL);
        if(hr!=S_OK) break;
        PWSTR id=NULL,name=NULL;
        if(SUCCEEDED(IShellItem_GetDisplayName(app,SIGDN_PARENTRELATIVEPARSING,&id))&&registered_id(id)&&
           SUCCEEDED(IShellItem_GetDisplayName(app,SIGDN_NORMALDISPLAY,&name))&&name&&*name) {
            RegisteredApplication *dst=&result->items[result->count];
            if(SUCCEEDED(StringCchCopyW(dst->id,ARRAYSIZE(dst->id),id))&&
               SUCCEEDED(StringCchCopyW(dst->name,ARRAYSIZE(dst->name),name))) result->count++;
        }
        CoTaskMemFree(name);
        CoTaskMemFree(id);
        IShellItem_Release(app);
    }
    IEnumShellItems_Release(list);
    return FAILED(hr)?hr:S_OK;
}
