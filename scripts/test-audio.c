// Read-only probe for both endpoints and the same session handles used by the mixer.
#include "../wb_bar/c/audio.c"
int main(void) {
    if(FAILED(OleInitialize(NULL))) return 1;
    BOOL mute=FALSE;
    int output=wb_audio(0,0,&mute),input=wb_audio(1,0,&mute);
    HMENU menu=CreatePopupMenu();
    ISimpleAudioVolume *levels[64];
    int n=session_list(levels,menu,ARRAYSIZE(levels));
    if(output>100||input>100||GetMenuItemCount(menu)<n) return 2;
    printf("Devices: %d output, %d input\n",wb_devices(NULL,(POINT){0},0,1),wb_devices(NULL,(POINT){0},1,1));
    for(int i=0;i<GetMenuItemCount(menu);i++) {
        HMENU sub=GetSubMenu(menu,i);
        if(sub&&GetMenuItemCount(sub)!=3) return 3;
    }
    for(int i=0;i<n;i++) {
        ISimpleAudioVolume_Release(levels[i]);
    }
    printf("Audio readback: output %s, input %s, %d sessions\n",
        output<0?"unavailable":"present",input<0?"unavailable":"present",n);
    DestroyMenu(menu); OleUninitialize(); return 0;
}
