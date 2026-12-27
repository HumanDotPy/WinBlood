// Endpoint access happens only on an explicit quick-settings interaction.
#define COBJMACROS
#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audiopolicy.h>
#include <stdio.h>

static const GUID enumerator_class={0xbcde0395,0xe52f,0x467c,{0x8e,0x3d,0xc4,0x57,0x92,0x91,0x69,0x2e}};
static const GUID enumerator_iid={0xa95664d2,0x9614,0x4f35,{0xa7,0x46,0xde,0x8d,0xb6,0x36,0x17,0xe6}};
static const GUID volume_iid={0x5cdf2c82,0x841e,0x4546,{0x97,0x22,0x0c,0xf7,0x40,0x78,0x22,0x9a}};

int wb_audio(int capture,int step,BOOL *muted) {
    IMMDeviceEnumerator *enumerator=NULL;
    IMMDevice *device=NULL;
    IAudioEndpointVolume *level=NULL;
    float value=0;
    int result=-1;
    if(FAILED(CoCreateInstance(&enumerator_class,NULL,CLSCTX_INPROC_SERVER,
            &enumerator_iid,(void**)&enumerator))) goto done;
    if(FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator,capture?eCapture:eRender,eMultimedia,&device))) goto done;
    if(FAILED(IMMDevice_Activate(device,&volume_iid,CLSCTX_ALL,NULL,(void**)&level))) goto done;
    if(FAILED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(level,&value))||
       FAILED(IAudioEndpointVolume_GetMute(level,muted))) goto done;
    if(step==1) {
        if(FAILED(IAudioEndpointVolume_SetMute(level,!*muted,NULL))) goto done;
        *muted=!*muted;
    } else if(step) {
        value+=step/100.0f;
        if(value<0) value=0;
        if(value>1) value=1;
        if(FAILED(IAudioEndpointVolume_SetMasterVolumeLevelScalar(level,value,NULL))) goto done;
    }
    result=(int)(value*100+0.5f);
done:
    if(level) IAudioEndpointVolume_Release(level);
    if(device) IMMDevice_Release(device);
    if(enumerator) IMMDeviceEnumerator_Release(enumerator);
    return result;
}

// Hold the exact session while a menu is open. PID or enumeration order
// alone can change when another player starts or closes during the interaction.
static const GUID manager_iid={0x77aa99a0,0x1bd6,0x484f,{0x8b,0xc7,0x2c,0x65,0x4c,0x9a,0x9b,0x6f}};
static const GUID session_iid={0xbfb7ff88,0x7239,0x4fc9,{0x8f,0xa2,0x07,0xc9,0x50,0xbe,0x9c,0x6d}};
static const GUID simple_iid={0x87ce5498,0x68d6,0x44e5,{0x92,0x15,0x6d,0xa4,0x7e,0xf8,0x83,0xd8}};
static int session_list(ISimpleAudioVolume **levels,HMENU menu,int limit) {
    IMMDeviceEnumerator *enumerator=NULL;
    IMMDevice *device=NULL;
    IAudioSessionManager2 *manager=NULL;
    IAudioSessionEnumerator *sessions=NULL;
    int count=0,used=0;
    if(FAILED(CoCreateInstance(&enumerator_class,NULL,CLSCTX_INPROC_SERVER,&enumerator_iid,(void**)&enumerator))||
       FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator,eRender,eMultimedia,&device))||
       FAILED(IMMDevice_Activate(device,&manager_iid,CLSCTX_ALL,NULL,(void**)&manager))||
       FAILED(IAudioSessionManager2_GetSessionEnumerator(manager,&sessions))||
       FAILED(IAudioSessionEnumerator_GetCount(sessions,&count))) goto done;
    for(int i=0;i<count&&used<limit;i++) {
        IAudioSessionControl *session=NULL;
        IAudioSessionControl2 *details=NULL;
        ISimpleAudioVolume *volume=NULL;
        AudioSessionState state;
        DWORD pid=0;
        float amount=0; BOOL muted=FALSE;
        WCHAR label[360],path[MAX_PATH]={0},*name=path;
        if(FAILED(IAudioSessionEnumerator_GetSession(sessions,i,&session))) continue;
        if(FAILED(IAudioSessionControl_GetState(session,&state))||state==AudioSessionStateExpired||
           FAILED(IAudioSessionControl_QueryInterface(session,&session_iid,(void**)&details))||
           FAILED(IAudioSessionControl2_GetProcessId(details,&pid))||
           FAILED(IAudioSessionControl_QueryInterface(session,&simple_iid,(void**)&volume))||
           FAILED(ISimpleAudioVolume_GetMasterVolume(volume,&amount))||
           FAILED(ISimpleAudioVolume_GetMute(volume,&muted))) goto next;
        HANDLE process=pid?OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid):NULL;
        DWORD len=MAX_PATH;
        if(process&&QueryFullProcessImageNameW(process,0,path,&len)) {
            WCHAR *sep=wcsrchr(path,L'\\'); if(sep) name=sep+1;
        } else if(pid) swprintf(path,MAX_PATH,L"Process %lu",pid);
        else name=L"System sounds";
        if(process) CloseHandle(process);
        swprintf(label,360,L"%ls    %d%%%ls",name,(int)(amount*100+.5f),muted?L"   Muted":L"");
        HMENU sub=CreatePopupMenu();
        if(!sub) goto next;
        AppendMenuW(sub,MF_STRING,1+used*3,muted?L"Unmute":L"Mute");
        AppendMenuW(sub,MF_STRING,2+used*3,L"Volume down  −5%");
        AppendMenuW(sub,MF_STRING,3+used*3,L"Volume up  +5%");
        if(!AppendMenuW(menu,MF_POPUP,(UINT_PTR)sub,label)) { DestroyMenu(sub); goto next; }
        levels[used++]=volume; volume=NULL;
next:
        if(volume) ISimpleAudioVolume_Release(volume);
        if(details) IAudioSessionControl2_Release(details);
        IAudioSessionControl_Release(session);
    }
done:
    if(sessions) IAudioSessionEnumerator_Release(sessions);
    if(manager) IAudioSessionManager2_Release(manager);
    if(device) IMMDevice_Release(device);
    if(enumerator) IMMDeviceEnumerator_Release(enumerator);
    return used;
}
void wb_mixer(HWND owner,POINT pt) {
    ISimpleAudioVolume *levels[64];
    HMENU menu=CreatePopupMenu();
    if(!menu) return;
    int count=session_list(levels,menu,ARRAYSIZE(levels));
    if(!count) AppendMenuW(menu,MF_GRAYED,0,L"No audio sessions on this output");
    int id=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,owner,NULL);
    DestroyMenu(menu);
    if(id>0&&id<=count*3) {
        int action=(id-1)%3;
        ISimpleAudioVolume *volume=levels[(id-1)/3];
        BOOL muted; float amount;
        HRESULT hr=E_FAIL;
        if(!action&&SUCCEEDED(ISimpleAudioVolume_GetMute(volume,&muted)))
            hr=ISimpleAudioVolume_SetMute(volume,!muted,NULL);
        else if(action&&SUCCEEDED(ISimpleAudioVolume_GetMasterVolume(volume,&amount))) {
            amount+=action==1?-.05f:.05f;
            hr=ISimpleAudioVolume_SetMasterVolume(volume,amount<0?0:amount>1?1:amount,NULL);
        }
        if(FAILED(hr)) MessageBeep(MB_ICONWARNING);
    }
    for(int i=0;i<count;i++) ISimpleAudioVolume_Release(levels[i]);
}
