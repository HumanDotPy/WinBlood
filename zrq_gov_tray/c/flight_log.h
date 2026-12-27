#pragma once
#include <windows.h>
#include <stdint.h>
uint8_t zrq_tray_append_frame(const char *file,size_t len,const char *old,size_t olen,const char *line,size_t bytes) {
    WCHAR path[2048],backup[2048];
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,file,(int)len,path,2047);
    int m=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,old,(int)olen,backup,2047);
    if(!n||!m||!bytes||bytes>MAXDWORD) return 0;
    path[n]=backup[m]=0;
    WIN32_FILE_ATTRIBUTE_DATA data;
    if(GetFileAttributesExW(path,GetFileExInfoStandard,&data)&&
        (data.nFileSizeHigh||data.nFileSizeLow+bytes>4194304)&&
        !MoveFileExW(path,backup,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return 0;
    HANDLE h=CreateFileW(path,FILE_APPEND_DATA,FILE_SHARE_READ,NULL,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if(h==INVALID_HANDLE_VALUE) return 0;
    DWORD written=0;
    BOOL ok=WriteFile(h,line,(DWORD)bytes,&written,NULL);
    CloseHandle(h);
    return ok&&written==bytes;
}
