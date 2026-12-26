#include "../wb_disk/c/disk_win32.c"
#include <assert.h>

int main(void) {
    for(int i=1;i<=256;i++) record_child("fixture","fixture",i,1,0);
    record_child("empty","empty",0,0,0);
    assert(child_count==257 && g_tot_bytes==32896);
    assert(g_tile_cnt==128);
    qsort(g_tiles,g_tile_cnt,sizeof(TmTile),cmp_tile);
    for(int i=0;i<128;i++) assert(g_tiles[i].bytes==256-i);
    uint64_t total=0;
    for(int i=0;i<36;i++) total+=g_tiles[i].bytes;
    RECT bounds={0,0,960,540};
    layout_tiles(0,36,bounds,total);
    for(int i=0;i<36;i++) {
        RECT a=g_tiles[i].rc;
        assert(!IsRectEmpty(&a));
        assert(a.left>=0 && a.top>=0 && a.right<=960 && a.bottom<=540);
        for(int j=0;j<i;j++) {
            RECT overlap;
            assert(!IntersectRect(&overlap,&a,&g_tiles[j].rc));
        }
    }
    return 0;
}
