#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include "../wb_disk/c/disk_win32.c"
#include <assert.h>

static void make_file(const WCHAR* dir, const WCHAR* name, DWORD bytes) {
    WCHAR path[1024]; swprintf(path, 1024, L"%ls\\%ls", dir, name);
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    assert(h != INVALID_HANDLE_VALUE);
    char buf[512]; memset(buf, 0x5A, sizeof(buf));
    DWORD written = 0; if(bytes) assert(WriteFile(h, buf, bytes, &written, NULL) && written == bytes);
    CloseHandle(h);
}

int main(void) {
    WCHAR base[MAX_PATH], root[MAX_PATH]; DWORD n = GetTempPathW(MAX_PATH, base); assert(n > 0 && n < MAX_PATH - 64);
    swprintf(root, MAX_PATH, L"%lswinblood-disk-qa-%lu", base, GetCurrentProcessId());
    assert(CreateDirectoryW(root, NULL) != 0);
    WCHAR bigDir[1024], deepDir[1024], emptyDir[1024];
    swprintf(bigDir, 1024, L"%ls\\bigDir", root); swprintf(deepDir, 1024, L"%ls\\deepDir", bigDir); swprintf(emptyDir, 1024, L"%ls\\emptyDir", root);
    assert(CreateDirectoryW(bigDir, NULL) && CreateDirectoryW(deepDir, NULL) && CreateDirectoryW(emptyDir, NULL));
    make_file(root, L"a.bin", 100); make_file(root, L"zero.bin", 0);
    make_file(bigDir, L"one.bin", 300); make_file(deepDir, L"two.bin", 200);

    char utf8[1024]; WideCharToMultiByte(CP_UTF8, 0, root, -1, utf8, sizeof(utf8), NULL, NULL);
    DiskScanJob* j = (DiskScanJob*)calloc(1, sizeof(DiskScanJob)); assert(j);
    strcpy(j->root, utf8);
    disk_scan_job_run(j);
    assert(!j->cancelled && !j->failed);
    assert(j->child_count == 4 && j->total_bytes == 600 && j->tile_cnt == 2);
    assert(j->tiles[0].bytes == 500);
    assert(j->tiles[1].bytes == 100);
    assert(strcmp(j->tiles[0].name, "bigDir") == 0 && j->tiles[0].files == 2);
    assert(InterlockedCompareExchange64(&j->files_seen, 0, 0) == 4);
    assert(InterlockedCompareExchange64(&j->folders_seen, 0, 0) == 3);
    assert(InterlockedCompareExchange64(&j->bytes_seen, 0, 0) == 600);
    assert(j->scan_ms <= 5000);

    // A pre-cancelled job returns promptly without publishing partial results.
    DiskScanJob* c = (DiskScanJob*)calloc(1, sizeof(DiskScanJob)); assert(c);
    strcpy(c->root, utf8); InterlockedExchange(&c->cancel, 1);
    disk_scan_job_run(c);
    assert(c->cancelled && c->tile_cnt == 0 && c->child_count == 0);

    // Live worker: progress becomes visible on another thread, then cancel stops early.
    WCHAR many[1024]; swprintf(many, 1024, L"%ls\\many", root); assert(CreateDirectoryW(many, NULL));
    for(int d=0; d<32; ++d){
        WCHAR sub[1100]; swprintf(sub,1100,L"%ls\\d%02d",many,d); assert(CreateDirectoryW(sub,NULL));
        for(int k=0;k<256;++k){ WCHAR nm[32]; swprintf(nm,32,L"f%03d.bin",k); make_file(sub,nm,0); }
    }
    DiskScanJob* live=(DiskScanJob*)calloc(1,sizeof(DiskScanJob)); assert(live);
    strcpy(live->root,utf8); live->notify=NULL; live->generation=1;
    HANDLE th=CreateThread(NULL,0,disk_scan_worker,live,0,NULL); assert(th);
    while(InterlockedCompareExchange64(&live->files_seen,0,0)==0 && WaitForSingleObject(th,0)==WAIT_TIMEOUT) Sleep(0);
    LONGLONG seen_before_cancel=InterlockedCompareExchange64(&live->files_seen,0,0);
    assert(seen_before_cancel>0); InterlockedExchange(&live->cancel,1);
    ULONGLONG cancel_t0=GetTickCount64();
    assert(WaitForSingleObject(th,5000)==WAIT_OBJECT_0);
    ULONGLONG cancel_ms=GetTickCount64()-cancel_t0; CloseHandle(th);
    assert(live->cancelled==1 && cancel_ms<2000);
    printf("live worker: progress visible at %lld files, canceled in %llu ms\n",(long long)seen_before_cancel,cancel_ms);
    free(live);
    for(int d=0; d<32; ++d){
        WCHAR sub[1100]; swprintf(sub,1100,L"%ls\\d%02d",many,d);
        for(int k=0;k<256;++k){ WCHAR pth[1200],nm[32]; swprintf(nm,32,L"f%03d.bin",k); swprintf(pth,1200,L"%ls\\%ls",sub,nm); DeleteFileW(pth); }
        assert(RemoveDirectoryW(sub));
    }
    assert(RemoveDirectoryW(many));
    free(j); free(c);
    WCHAR p[1024];
    swprintf(p, 1024, L"%ls\\a.bin", root); DeleteFileW(p);
    swprintf(p, 1024, L"%ls\\zero.bin", root); DeleteFileW(p);
    swprintf(p, 1024, L"%ls\\one.bin", bigDir); DeleteFileW(p);
    swprintf(p, 1024, L"%ls\\two.bin", deepDir); DeleteFileW(p);
    assert(RemoveDirectoryW(deepDir) && RemoveDirectoryW(bigDir) && RemoveDirectoryW(emptyDir) && RemoveDirectoryW(root));
    puts("disk async worker core: PASS (nested totals, progress counters, cancellation)");
    return 0;
}
