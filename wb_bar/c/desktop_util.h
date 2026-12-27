#pragma once
static int convert(const char *p,size_t n,WCHAR *out,int cap) {
    int len=n?MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,p,(int)n,out,cap-1):0;
    out[len]=0;
    return len||!n;
}
static int same_desktop(HWND owner,DWORD *pid) {
    DWORD tid=GetWindowThreadProcessId(owner,pid),size;
    WCHAR mine[96],other[96];
    return tid&&GetUserObjectInformationW(GetThreadDesktop(tid),UOI_NAME,other,sizeof(other),&size)&&
        GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,mine,sizeof(mine),&size)&&
        !_wcsicmp(mine,other);
}
