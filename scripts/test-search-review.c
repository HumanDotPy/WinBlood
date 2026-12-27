// No service startup, raw disk access or pipe traffic. Index only the supplied fixture.
#include "../zrq_find_svc/c/mft_svc.c"
#define CHECK(x) do {if(!(x)){fprintf(stderr,"search check failed at %d (%lu)\n",__LINE__,GetLastError());return 1;}}while(0)
int main(int argc,char **argv) {
    CHECK(argc==4);
    init_lo();zrqs2_init_tables();
    Zrqs2QuerySpec sp={0};
    char term[130];memset(term,'x',sizeof(term));
    CHECK(!parse_toks_into_spec(term,128,&sp));
    CHECK(!parse_exts_into_spec(term,25,&sp));
    CHECK(!parse_toks_into_spec("a\tb\tc\td\te\tf\tg\th\ti",17,&sp));
    zrqs2_set_snapshot_security(0,argv[3]);
    uint64_t n=0;
    CHECK(zrqs2_build_from_dirwalk(argv[1],'T',argv[2],&n)&&n>=240);
    static Zrqs2Volume v;
    CHECK(zrqs2_map_snapshot(&v,argv[2]));
    strcpy(v.root_prefix,argv[1]);v.loaded=1;
    static Zrqs2Hit hits[48];Zrqs2QueryStats st;
    for(int m=0;m<2;m++) for(int page=0;page<2;page++) {
        memset(&sp,0,sizeof(sp));
        sp.sort_mode=m?ZRQ_SORT_NAME_ASC:ZRQ_SORT_PATH_ASC;
        sp.limit=48;sp.offset=48*page;
        CHECK(parse_toks_into_spec("needle",6,&sp));
        zrqs2_query_volumes(&v,1,&sp,hits,48,&st);
        CHECK(st.hit_count==48);
        for(int i=0;i<48;i++) {
            char suffix[64];sprintf(suffix,"\\a%03d-needle.txt",i+48*page);
            CHECK(strstr(hits[i].path,suffix));
        }
    }
    memset(&sp,0,sizeof(sp));sp.limit=48;
    strcpy(sp.content_needle,"tailtext");sp.content_len=8;
    CHECK(parse_toks_into_spec("content",7,&sp));
    zrqs2_query_volumes(&v,1,&sp,hits,48,&st);
    CHECK(st.hit_count==2);
    zrqs2_unmap_volume(&v);
    puts("Search constraints, alphabetical pages, 5 MiB tail and UTF-16 passed");
    return 0;
}
