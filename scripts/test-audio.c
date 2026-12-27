// Read-only probe for both endpoints and the same session handles used by the mixer.
#include "../wb_bar/c/audio.c"
static HSTRING fake[2];
static int deny;
static HRESULT WINAPI read_role(IUnknown *p,DWORD pid,EDataFlow flow,ERole role,HSTRING *out) {
    return WindowsDuplicateString(fake[role],out);
}
static HRESULT WINAPI write_role(IUnknown *p,DWORD pid,EDataFlow flow,ERole role,HSTRING value) {
    if(deny&&role==eMultimedia) return E_ACCESSDENIED;
    WindowsDeleteString(fake[role]);
    return WindowsDuplicateString(value,&fake[role]);
}
int main(void) {
    OutputPolicy mock={NULL,write_role,read_role,1};
    deny=1;
    if(set_output(&mock,L"speaker")||fake[0]||fake[1]) return 4;
    deny=0;
    if(!set_output(&mock,L"headphones")||!fake[0]||!fake[1]||!set_output(&mock,NULL)||fake[0]||fake[1]) return 5;
    if(FAILED(OleInitialize(NULL))) return 1;
    BOOL mute=FALSE;
    int output=wb_audio(0,0,&mute),input=wb_audio(1,0,&mute);
    HMENU menu=CreatePopupMenu();
    ISimpleAudioVolume *levels[64];
    OutputPolicy live={0};
    if(open_policy(&live,GetCurrentProcessId())) {
        HSTRING id=NULL;
        HRESULT hr=live.read(live.factory,live.pid,eRender,eMultimedia,&id);
        printf("App output readback HRESULT %lx\n",(long)hr);
        WindowsDeleteString(id);
        IUnknown_Release(live.factory);
    }
    HANDLE processes[64]={0};
    int n=session_list(levels,processes,menu,ARRAYSIZE(levels));
    if(output>100||input>100||GetMenuItemCount(menu)<n) return 2;
    printf("Devices: %d output, %d input\n",wb_devices(NULL,(POINT){0},0,1),wb_devices(NULL,(POINT){0},1,1));
    for(int i=0;i<GetMenuItemCount(menu);i++) {
        HMENU sub=GetSubMenu(menu,i);
        if(sub&&GetMenuItemCount(sub)!=3&&GetMenuItemCount(sub)!=4) return 3;
    }
    for(int i=0;i<n;i++) {
        if(processes[i]) CloseHandle(processes[i]);
        ISimpleAudioVolume_Release(levels[i]);
    }
    printf("Audio readback: output %s, input %s, %d sessions\n",
        output<0?"unavailable":"present",input<0?"unavailable":"present",n);
    DestroyMenu(menu); OleUninitialize(); return 0;
}
