#pragma once
#include <windows.h>
#include <wchar.h>

// A display filter only. The service still enforces its own access checks.
typedef struct SearchExclusions {
    WCHAR text[32769];
    struct { int start, length, absolute; } rules[256];
    int count;
} SearchExclusions;

static void parse_exclusions(SearchExclusions *list,const char *bytes,int len) {
    list->count=0;
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes,len,list->text,32768);
    list->text[n]=0;
    for(int i=0;i<n;i++) if(list->text[i]==L'/') list->text[i]=L'\\';
    int pos=n && list->text[0]==0xfeff;
    while(pos<n && list->count<256) {
        int start=pos;
        while(pos<n && list->text[pos]!=L'\n') pos++;
        int end=pos++;
        while(start<end && wcschr(L" \t",list->text[start])) start++;
        while(end>start && wcschr(L" \t\r\\",list->text[end-1])) end--;
        if(end==start || list->text[start]==L'#') continue;
        int i=list->count++;
        list->rules[i].start=start;
        list->rules[i].length=end-start;
        list->rules[i].absolute=list->text[start]==L'\\'||(end-start>=2 && list->text[start+1]==L':');
    }
}

static int excluded_path(const SearchExclusions *list,const char *path) {
    if(!list->count) return 0;
    WCHAR wide[4096];
    int len=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,wide,4096)-1;
    if(len<0) return 1;
    for(int i=0;i<len;i++) if(wide[i]==L'/') wide[i]=L'\\';
    for(int p=0;p<len;p++) {
        if(p && wide[p-1]!=L'\\') continue;
        for(int i=0;i<list->count;i++) {
            if(p && list->rules[i].absolute) continue;
            int size=list->rules[i].length;
            if(p+size>len || (p+size<len && wide[p+size]!=L'\\')) continue;
            if(CompareStringOrdinal(wide+p,size,list->text+list->rules[i].start,size,TRUE)==CSTR_EQUAL) return 1;
        }
    }
    return 0;
}

static int load_exclusions(SearchExclusions *list,char *buf) {
    WCHAR file[1024];
    list->count=0;
    DWORD n=GetEnvironmentVariableW(L"LOCALAPPDATA",file,960);
    if(!n||n>=960) return 0;
    wcscat_s(file,1024,L"\\WinBlood\\search-exclude.txt");
    HANDLE h=CreateFileW(file,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(h==INVALID_HANDLE_VALUE) return 0;

    DWORD size=0;
    if(ReadFile(h,buf,32769,&size,NULL)&&size&&size<=32768)
        parse_exclusions(list,buf,(int)size);
    CloseHandle(h);
    return list->count?(int)size:0;
}
