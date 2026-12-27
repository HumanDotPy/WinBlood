#include "../wb_files/c/files_win32.c"
#define REQUIRE(x) do { if(!(x)) { fprintf(stderr,"Transfer test failed at %d\n",__LINE__); return 1; } } while(0)
int main(int argc,char **argv) {
    REQUIRE(argc==3&&SUCCEEDED(OleInitialize(NULL)));
    g_rows=VirtualAlloc(NULL,MAX_FM_ROWS*sizeof(FmRow),MEM_RESERVE,PAGE_READWRITE);
    g_vis=calloc(MAX_FM_ROWS,sizeof(int));
    g_fm_hwnd=CreateWindowW(L"STATIC",L"Transfer test",WS_POPUP,0,0,400,400,NULL,NULL,NULL,NULL);
    REQUIRE(g_rows&&g_vis&&g_fm_hwnd);
    REQUIRE(SUCCEEDED(RegisterDragDrop(g_fm_hwnd,&fm_target.api)));
    fm_load_dir(argv[1]);
    REQUIRE(g_vis_cnt==3&&pick_count==1);
    fm_select(2,0,1);
    REQUIRE(pick_count==3);
    fm_select(1,1,0);
    REQUIRE(pick_count==2);
    g_sort_desc=!g_sort_desc;
    fm_rebuild_vis();
    REQUIRE(pick_count==2&&!picked[g_vis[1]]);
    strcpy(g_find_lo,"alpha");
    fm_rebuild_vis();
    REQUIRE(pick_count==1&&g_vis_cnt==1);
    g_find_lo[0]=0;
    fm_rebuild_vis();
    REQUIRE(pick_count==1&&g_vis_cnt==3);
    fm_select(0,0,0); fm_select(2,1,0);
    REQUIRE(pick_count==2);
    IContextMenu *menu=NULL;
    REQUIRE(SUCCEEDED(fm_group(&IID_IContextMenu,(void**)&menu)));
    menu->lpVtbl->Release(menu);
    IDataObject *data=NULL;
    REQUIRE(SUCCEEDED(fm_group(&IID_IDataObject,(void**)&data)));
    FORMATETC fmt={CF_HDROP,NULL,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
    STGMEDIUM medium={0};
    REQUIRE(SUCCEEDED(data->lpVtbl->GetData(data,&fmt,&medium)));
    REQUIRE(DragQueryFileW((HDROP)medium.hGlobal,0xffffffff,NULL,0)==2);
    ReleaseStgMedium(&medium);
    fm_load_dir(argv[2]);
    g_rc_list_area=(RECT){0,0,300,300};
    DWORD effect=DROPEFFECT_COPY;
    POINTL pt={10,50};
    fm_dragging=1;
    REQUIRE(SUCCEEDED(fm_enter(&fm_target.api,data,MK_LBUTTON|MK_CONTROL,pt,&effect))&&!effect);
    fm_leave(&fm_target.api);
    fm_dragging=0;
    effect=DROPEFFECT_COPY;
    REQUIRE(SUCCEEDED(fm_enter(&fm_target.api,data,MK_LBUTTON|MK_CONTROL,pt,&effect))&&effect==DROPEFFECT_COPY);
    // Release over a newly entered destination after the key state changed.
    fm_detach_drop(&fm_target,1);
    REQUIRE(SUCCEEDED(fm_drop(&fm_target.api,data,MK_CONTROL,pt,&effect)));
    data->lpVtbl->Release(data);
    REQUIRE(!fm_target.data&&!fm_target.delegate);
    RevokeDragDrop(g_fm_hwnd);
    DestroyWindow(g_fm_hwnd);
    OleUninitialize();
    return 0;
}
