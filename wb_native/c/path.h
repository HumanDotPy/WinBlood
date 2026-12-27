#pragma once
#include <windows.h>
static inline int wb_extend(WCHAR *path,size_t cap) {
    size_t n=wcslen(path);
    if(n<240 || !wcsncmp(path,L"\\\\?\\",4)) return (int)n;
    WCHAR absolute[4096];
    DWORD count=GetFullPathNameW(path,4096,absolute,NULL);
    if(!count||count>=4096) return 0;
    int unc=!wcsncmp(absolute,L"\\\\",2);
    if(count+(unc?6:4)>=cap) return 0;
    wcscpy(path,unc?L"\\\\?\\UNC\\":L"\\\\?\\");
    wcscat(path,absolute+(unc?2:0));
    return (int)wcslen(path);
}
static inline int utf8_to_wide_ext(const char *src,WCHAR *path,int cap) {
    if(!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,src,-1,path,cap)) { path[0]=0; return 0; }
    for(WCHAR *p=path;*p;p++) if(*p=='/') *p='\\';
    int n=wb_extend(path,cap);
    if(!n) path[0]=0;
    return n;
}
