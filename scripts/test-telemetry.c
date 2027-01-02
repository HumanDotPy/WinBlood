#define _CRT_SECURE_NO_WARNINGS
#include "../zrq_gov_tray/c/tm_model.c"
#include "../zrq_gov_tray/c/flight_log.h"
#include "../zrq_gov_core/c/processor_groups.h"
#define CHECK(x) do {if(!(x)){fprintf(stderr,"telemetry fixture failed at %d\n",__LINE__);return 1;}}while(0)
static TmViewModel m;
static ZrqFullFrame f;
static ZrqProcInfo p[6];
int main(void) {
    PDH_FMT_COUNTERVALUE_ITEM_A items[130]={0};
    char names[128][16];
    for(int i=0;i<128;i++) {
        sprintf(names[i],"%d,%d",i/64,i%64);
        items[i].szName=names[i];
        items[i].FmtValue.doubleValue=i<64?0:100;
    }
    items[128].szName="_Total";items[129].szName="1,_Total";
    CHECK(fold_processors(&f,items,130,128)&&f.core_count==128&&f.cpu_total_permille==500);
    CHECK(!fold_processors(&f,items,63,128));
    tm_model_init(&m);
    for(int i=0;i<6;i++) {
        p[i].pid=i+1;
        strcpy(p[i].app_name,"Setup");
        strcpy(p[i].name,i<2?"setup.exe":i==2?"msedgewebview2.exe":"svchost.exe");
        sprintf(p[i].exe_path,"%c:\\%s",'C'+(i==1),p[i].name);
    }
    strcpy(p[3].services,"Dnscache");
    p[0].proc_flags=ZRQ_PFLAG_HAS_WINDOW;
    p[2].ppid=1;p[2].cpu_permille=334;
    for(int col=0;col<=TM_COL_TCP_CONN;col++) {
        m.sort_col=col;
        tm_model_rebuild(&m,&f,p,6);
        CHECK(m.group_count==5&&m.app_group_count==1&&m.bg_group_count==4);
        CHECK(strstr(m.groups[2].display_name,"Dnscache"));
        CHECK(m.groups[0].child_count==2&&m.groups[0].cpu_permille==334);
        CHECK(m.rows[0].kind==TM_ROW_SECTION&&m.rows[2].kind==TM_ROW_SECTION);
    }
    char name[80],old[96],line[128];
    sprintf(name,"flight-test-%lu.tmp",GetCurrentProcessId());
    sprintf(old,"%s.old",name);
    memset(line,'x',sizeof(line));
    line[127]='\n';
    static char data[4194304];
    IO_COUNTERS a,b;
    for(int mode=0;mode<2;mode++) {
        FILE *file=fopen(name,"wbx");CHECK(file);
        int len=sizeof(data)-100*sizeof(line);
        CHECK(fwrite(data,1,len,file)==len);fclose(file);
        CHECK(GetProcessIoCounters(GetCurrentProcess(),&a));
        ULONGLONG start=GetTickCount64();
        for(int i=0;i<100;i++) {
            if(mode) CHECK(zrq_tray_append_frame(name,strlen(name),old,strlen(old),line,sizeof(line)));
            else {
                file=fopen(name,"rb");CHECK(file);
                CHECK(fread(data,1,len,file)==len);fclose(file);
                memcpy(data+len,line,sizeof(line));len+=sizeof(line);
                file=fopen(name,"wb");CHECK(file);
                CHECK(fwrite(data,1,len,file)==len);fclose(file);
            }
        }
        CHECK(GetProcessIoCounters(GetCurrentProcess(),&b));
        printf("%s 100 frames: %llu ms, %llu bytes written\n",mode?"append":"rewrite",GetTickCount64()-start,b.WriteTransferCount-a.WriteTransferCount);
        if(mode) {
            CHECK(b.WriteTransferCount-a.WriteTransferCount==100*sizeof(line));
            CHECK(zrq_tray_append_frame(name,strlen(name),old,strlen(old),line,sizeof(line)));
            WIN32_FILE_ATTRIBUTE_DATA d;
            CHECK(GetFileAttributesExA(old,GetFileExInfoStandard,&d)&&d.nFileSizeLow==sizeof(data));
            CHECK(DeleteFileA(old));
        }
        CHECK(DeleteFileA(name));
    }
    return 0;
}
