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
    Zrqs2Volume *v=&g_svc.vols[0];
    CHECK(zrqs2_map_snapshot(v,argv[2]));
    strcpy(v->root_prefix,argv[1]);v->loaded=1;
    static Zrqs2Hit hits[48];Zrqs2QueryStats st;
    for(int m=0;m<2;m++) for(int page=0;page<2;page++) {
        memset(&sp,0,sizeof(sp));
        sp.sort_mode=m?ZRQ_SORT_NAME_ASC:ZRQ_SORT_PATH_ASC;
        sp.limit=48;sp.offset=48*page;
        CHECK(parse_toks_into_spec("needle",6,&sp));
        zrqs2_query_volumes(v,1,&sp,hits,48,&st);
        CHECK(st.hit_count==48);
        for(int i=0;i<48;i++) {
            char suffix[64];sprintf(suffix,"\\a%03d-needle.txt",i+48*page);
            CHECK(strstr(hits[i].path,suffix));
        }
    }
    memset(&sp,0,sizeof(sp));sp.limit=48;
    strcpy(sp.content_needle,"tailtext");sp.content_len=8;
    CHECK(parse_toks_into_spec("content",7,&sp));
    zrqs2_query_volumes(v,1,&sp,hits,48,&st);
    CHECK(st.hit_count==2);
    strcpy(sp.content_needle,"\xc3\xa9""clair");sp.content_len=7;
    zrqs2_query_volumes(v,1,&sp,hits,48,&st);
    CHECK(st.hit_count==1&&strstr(hits[0].path,"content-c.txt"));
    SearchExclusions rules={0};parse_exclusions(&rules,"blocked",7);
    memset(&sp,0,sizeof(sp));sp.exclusions=&rules;sp.limit=48;
    CHECK(parse_toks_into_spec("filter",6,&sp));
    zrqs2_query_volumes(v,1,&sp,hits,48,&st);
    CHECK(st.hit_count==1&&strstr(hits[0].path,"visible-filter.txt"));
    g_svc.vol_count=1;g_svc.ready=1;
    HANDLE self=NULL,reader=NULL;
    CHECK(OpenProcessToken(GetCurrentProcess(),TOKEN_DUPLICATE|TOKEN_QUERY,&self));
    CHECK(DuplicateToken(self,SecurityImpersonation,&reader));
    BYTE req[512]={ZRQ_OP_QUERY_V2,0,ZRQ_QFLAG_EXCLUSIONS},resp[8192]={0};
    zrq_put_u16(req+4,48);zrq_put_u16(req+12,6);
    memcpy(req+40,"filterblocked",13);
    CHECK(handle_query_v2(req,53,resp,sizeof(resp),reader)>37);
    CHECK(resp[0]==ZRQ_ST_OK&&zrq_get_u32(resp+33)==1&&strstr((char*)resp+62,"visible-filter.txt"));
    CHECK(handle_query_v2(req,53,resp,sizeof(resp),NULL)==1&&resp[0]==ZRQ_ST_DENIED);
    req[2]=0;zrq_put_u16(req+12,128);memset(req+40,'x',128);
    CHECK(handle_query_v2(req,168,resp,sizeof(resp),reader)==1&&resp[0]==ZRQ_ST_ERR);
    CloseHandle(reader);CloseHandle(self);
    zrqs2_unmap_volume(v);
    puts("Search constraints, alphabetical pages, pre-ranking exclusions, 5 MiB tail, split Unicode and UTF-16 passed");
    return 0;
}
