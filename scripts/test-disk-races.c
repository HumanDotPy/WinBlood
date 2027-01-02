// Deterministic competing opens at the exact commit boundaries. All names
// are private to one fresh fixture. Run from the isolated checkout.
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

uint64_t wb_disk_move_begin(const uint8_t *,size_t,const uint8_t *,size_t,const uint8_t *,size_t,uint8_t);
int32_t wb_disk_move_publish(uint64_t,const uint8_t *,size_t);
int32_t wb_disk_move_finish(uint64_t);
void wb_disk_move_close(uint64_t);
#define ARG(x) (const uint8_t *)(x),strlen(x)

static void create(const char *path, const char *data) {
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    DWORD n;
    assert(h != INVALID_HANDLE_VALUE);
    assert(WriteFile(h, data, (DWORD)strlen(data), &n, NULL) && n == strlen(data));
    CloseHandle(h);
}

int main(void) {
    char cwd[MAX_PATH], root[MAX_PATH], dir[MAX_PATH], src[MAX_PATH];
    char dst[MAX_PATH], other[MAX_PATH], ledger[MAX_PATH], spare[MAX_PATH];
    assert(GetCurrentDirectoryA(MAX_PATH, cwd) && strlen(cwd) < MAX_PATH-90);
    sprintf(root, "%s\\wb-race-%lu-%lu", cwd, GetCurrentProcessId(), GetTickCount());
    assert(CreateDirectoryA(root,NULL));
    sprintf(dir,"%s\\source",root);
    assert(CreateDirectoryA(dir,NULL));
    sprintf(src,"%s\\payload.bin",dir);
    sprintf(dst,"%s\\original",root);
    sprintf(other,"%s\\competitor",root);
    sprintf(spare,"%s\\spare",root);
    sprintf(ledger,"%s\\ledger.json",root);
    create(src,"verified");
    create(other,"foreign");
    create(ledger,"{}");
    uint64_t m = wb_disk_move_begin(ARG(src),ARG(dst),ARG(ledger),1);
    assert(m);
    assert(!MoveFileA(dir,spare));
    assert(!MoveFileA(src,spare));
    assert(!DeleteFileA(src));
    assert(!MoveFileExA(other,src,MOVEFILE_REPLACE_EXISTING));
    assert(!wb_disk_move_begin(ARG(other),ARG(spare),ARG(ledger),1));
    assert(!wb_disk_move_publish(m,ARG("mismatch")));
    create(dst,"racer");
    assert(!wb_disk_move_publish(m,ARG("verified")));
    assert(!wb_disk_move_finish(m));
    wb_disk_move_close(m);
    char check[6] = {0};
    FILE *f = fopen(dst,"rb");
    assert(f && fread(check,1,5,f)==5 && !strcmp(check,"racer"));
    fclose(f);
    assert(DeleteFileA(dst));
    m = wb_disk_move_begin(ARG(src),ARG(dst),ARG(ledger),1);
    assert(m && wb_disk_move_publish(m,ARG("verified")));
    assert(!MoveFileExA(other,dst,MOVEFILE_REPLACE_EXISTING));
    assert(wb_disk_move_finish(m));
    wb_disk_move_close(m);
    assert(GetFileAttributesA(src)==INVALID_FILE_ATTRIBUTES);
    assert(DeleteFileA(dst) && DeleteFileA(other) && DeleteFileA(ledger));
    assert(RemoveDirectoryA(dir) && RemoveDirectoryA(root));
    puts("PASS source, ancestor, ledger and destination race boundaries");
    return 0;
}
