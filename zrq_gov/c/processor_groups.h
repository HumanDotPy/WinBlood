#pragma once
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include "probe_win32.h"

// Processor Information exposes numeric node,processor instances plus
// per-node and system totals. Count each logical processor exactly once.
static int fold_processors(ZrqFullFrame *f,const PDH_FMT_COUNTERVALUE_ITEM_A *items,DWORD count,DWORD expected) {
    if(!expected||expected>ZRQ_MAX_CORES) return 0;
    uint32_t n=0,sum=0;
    for(DWORD i=0;i<count;i++) {
        const char *name=items[i].szName;
        if(!name||*name<'0'||*name>'9') continue;
        while(*name>='0'&&*name<='9') name++;
        if(*name++!=','||*name<'0'||*name>'9') continue;
        while(*name>='0'&&*name<='9') name++;
        if(*name) continue;
        PDH_FMT_COUNTERVALUE cv=items[i].FmtValue;
        if(n>=expected||(cv.CStatus!=ERROR_SUCCESS&&cv.CStatus!=PDH_CSTATUS_NEW_DATA)||!(cv.doubleValue>=0)) return 0;
        uint32_t pm=cv.doubleValue>=100?1000:(uint32_t)(cv.doubleValue*10+.5);
        f->core_permille[n++]=pm;
        sum+=pm;
    }
    if(n!=expected) return 0;
    f->core_count=n;
    f->cpu_total_permille=(sum+n/2)/n;
    return 1;
}
