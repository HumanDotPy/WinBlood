#include "../../wb_native/c/update.h"
#include <stdint.h>
#include <winhttp.h>
#include <shellapi.h>

static WCHAR repo[160];
static BOOL nightly;
static HANDLE check_lock;

uint8_t wb_setup_installed(void) {
    WCHAR path[MAX_PATH];
    return wb_neighbor(path,L"updates.ini") && GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES;
}

// Use the protected installer directory, never the caller's working directory.
int32_t wb_setup_update_config(uint8_t scheduled,char *version,size_t capacity) {
    WCHAR path[MAX_PATH],value[32];
    if(!wb_neighbor(path,L"updates.ini")) return -1;
    DWORD n=GetPrivateProfileStringW(L"Updates",L"Repository",L"",repo,160,path);
    if(!n || n>=159 || repo[0]=='/' || repo[n-1]=='/') return -1;
    int separators=0;
    for(DWORD i=0;i<n;i++) {
        WCHAR c=repo[i];
        if(c=='/') separators++;
        else if(!((c>='a' && c<='z') || (c>='A' && c<='Z') ||
                  (c>='0' && c<='9') || c=='-' || c=='_' || c=='.')) return -1;
    }
    if(separators!=1 || wcsstr(repo,L"..") || wcsstr(repo,L"/.") || repo[0]=='.') return -1;
    nightly=GetPrivateProfileIntW(L"Updates",L"Nightly",0,path)!=0;
    n=GetPrivateProfileStringW(L"Updates",L"Version",L"",value,32,path);
    if(!n || n>=31 || n>=capacity) return -1;
    for(DWORD i=0;i<n;i++) {
        if(value[i]>127) return -1;
        version[i]=(char)value[i];
    }
    if(scheduled) {
        check_lock=CreateMutexW(NULL,FALSE,L"Local\\WinBloodScheduledCheck");
        if(!check_lock || GetLastError()==ERROR_ALREADY_EXISTS || !wb_due(nightly)) return 0;
        if(!wb_neighbor(path,L"automatic.ini") || GetFileAttributesW(path)==INVALID_FILE_ATTRIBUTES) return 0;
        FILETIME time;
        GetSystemTimeAsFileTime(&time);
        if(RegSetKeyValueW(HKEY_CURRENT_USER,WB_CHECK_KEY,nightly?L"Nightly":L"Stable",
            REG_QWORD,&time,sizeof(time))!=ERROR_SUCCESS) return 0;
    }
    return nightly ? -(int)n-1 : (int)n;
}

int32_t wb_setup_fetch_releases(char *out,size_t capacity) {
    WCHAR path[240];
    swprintf_s(path,240,L"/repos/%ls/releases%ls",repo,nightly?L"?per_page=30":L"/latest");
    HINTERNET session=WinHttpOpen(L"WinBlood-Updates/1",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,NULL,NULL,0);
    if(!session) return 0;
    WinHttpSetTimeouts(session,4000,5000,5000,7000);
    HINTERNET host=WinHttpConnect(session,L"api.github.com",INTERNET_DEFAULT_HTTPS_PORT,0);
    HINTERNET request=host?WinHttpOpenRequest(host,L"GET",path,NULL,NULL,NULL,WINHTTP_FLAG_SECURE):NULL;
    DWORD status=0,size=sizeof(status),used=0,bytes=0,policy=WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    int result=0;
    ULONGLONG start=GetTickCount64();
    if(request && WinHttpSetOption(request,WINHTTP_OPTION_REDIRECT_POLICY,&policy,sizeof(policy)) &&
       WinHttpSendRequest(request,L"Accept: application/vnd.github+json\r\n",(DWORD)-1,NULL,0,0,0) &&
       WinHttpReceiveResponse(request,NULL) &&
       WinHttpQueryHeaders(request,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,NULL,&status,&size,NULL)
       && status==200) {
        while(used<capacity && GetTickCount64()-start<20000 &&
              WinHttpReadData(request,out+used,(DWORD)capacity-used,&bytes)) {
            if(!bytes) { result=(int)used; break; }
            used+=bytes;
        }
    }
    if(request) WinHttpCloseHandle(request);
    if(host) WinHttpCloseHandle(host);
    WinHttpCloseHandle(session);
    return result;
}

// Never execute, download or elevate an asset supplied by the feed.
uint8_t wb_setup_update_notice(uint8_t state,const char *version,size_t length) {
    if(state!=2) {
        const WCHAR *messages[]={L"Update checks are unavailable in this local build.",
            L"WinBlood is up to date.",L"",L"Could not check GitHub Releases. Try again later."};
        MessageBoxW(NULL,messages[state],L"WinBlood Updates",MB_OK|MB_ICONINFORMATION);
        return 0;
    }
    WCHAR tag[40],url[300],msg[240];
    swprintf_s(tag,40,L"%lsv%.*hs",nightly?L"nightly-":L"",(int)length,version);
    swprintf_s(msg,240,L"WinBlood %ls is available.\n\nView the release notes and installer on GitHub?",tag);
    if(MessageBoxW(NULL,msg,L"WinBlood Updates",MB_YESNO|MB_ICONINFORMATION)==IDYES) {
        swprintf_s(url,300,L"https://github.com/%ls/releases/tag/%ls",repo,tag);
        if((INT_PTR)ShellExecuteW(NULL,L"open",url,NULL,NULL,SW_SHOWNORMAL)<=32)
            MessageBoxW(NULL,url,L"Open this release in your browser",MB_OK);
    }
    return 0;
}
