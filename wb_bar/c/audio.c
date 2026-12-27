// Endpoint access happens only on an explicit quick-settings interaction.
#define COBJMACROS
#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audiopolicy.h>
#include <stdio.h>
#include <propsys.h>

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
static int append_sessions(IMMDevice *device,ISimpleAudioVolume **levels,HANDLE *processes,HMENU menu,int used,int limit) {
    IAudioSessionManager2 *manager=NULL;
    IAudioSessionEnumerator *sessions=NULL;
    int count=0;
    if(FAILED(IMMDevice_Activate(device,&manager_iid,CLSCTX_ALL,NULL,(void**)&manager))||
       FAILED(IAudioSessionManager2_GetSessionEnumerator(manager,&sessions))||
       FAILED(IAudioSessionEnumerator_GetCount(sessions,&count))) goto done;
    for(int i=0;i<count&&used<limit;i++) {
        HANDLE process=NULL;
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
        process=pid?OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid):NULL;
        DWORD len=MAX_PATH;
        if(process&&QueryFullProcessImageNameW(process,0,path,&len)) {
            WCHAR *sep=wcsrchr(path,L'\\'); if(sep) name=sep+1;
        } else if(pid) swprintf(path,MAX_PATH,L"Process %lu",pid);
        else name=L"System sounds";
        swprintf(label,360,L"%ls    %d%%%ls",name,(int)(amount*100+.5f),muted?L"   Muted":L"");
        HMENU sub=CreatePopupMenu();
        if(!sub) goto next;
        AppendMenuW(sub,MF_STRING,1+used*4,muted?L"Unmute":L"Mute");
        AppendMenuW(sub,MF_STRING,2+used*4,L"Volume down  −5%");
        AppendMenuW(sub,MF_STRING,3+used*4,L"Volume up  +5%");
        if(pid) AppendMenuW(sub,MF_STRING|(process?0:MF_GRAYED),4+used*4,L"Output for this app…");
        if(!AppendMenuW(menu,MF_POPUP,(UINT_PTR)sub,label)) { DestroyMenu(sub); goto next; }
        processes[used]=process;process=NULL;
        levels[used++]=volume; volume=NULL;
next:
        if(process) CloseHandle(process);
        if(volume) ISimpleAudioVolume_Release(volume);
        if(details) IAudioSessionControl2_Release(details);
        IAudioSessionControl_Release(session);
    }
done:
    if(sessions) IAudioSessionEnumerator_Release(sessions);
    if(manager) IAudioSessionManager2_Release(manager);
    return used;
}
static const PROPERTYKEY friendly={{0xa45c254e,0xdf1c,0x4efd,{0x80,0x20,0x67,0xd1,0x46,0xa8,0x50,0xe0}},14};
static void device_name(IMMDevice *device,WCHAR *name) {
    IPropertyStore *store=NULL;
    PROPVARIANT v={0};
    wcscpy_s(name,256,L"Audio endpoint");
    if(SUCCEEDED(IMMDevice_OpenPropertyStore(device,STGM_READ,&store))) {
        if(SUCCEEDED(IPropertyStore_GetValue(store,&friendly,&v))&&v.vt==VT_LPWSTR&&v.pwszVal)
            wcsncpy_s(name,256,v.pwszVal,_TRUNCATE);
        PropVariantClear(&v);
        IPropertyStore_Release(store);
    }
}
static int session_list(ISimpleAudioVolume **levels,HANDLE *processes,HMENU menu,int limit) {
    IMMDeviceEnumerator *e=NULL;
    IMMDeviceCollection *list=NULL;
    UINT count=0;
    int used=0;
    if(SUCCEEDED(CoCreateInstance(&enumerator_class,NULL,CLSCTX_INPROC_SERVER,&enumerator_iid,(void**)&e))) {
        if(SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(e,eRender,DEVICE_STATE_ACTIVE,&list))) {
            IMMDeviceCollection_GetCount(list,&count);
            for(UINT i=0;i<count&&used<limit;i++) {
                IMMDevice *d=NULL;
                if(FAILED(IMMDeviceCollection_Item(list,i,&d))) continue;
                WCHAR name[256];device_name(d,name);
                int start=used;
                used=append_sessions(d,levels,processes,menu,used,limit);
                if(used>start) InsertMenuW(menu,GetMenuItemCount(menu)-(used-start),MF_BYPOSITION|MF_GRAYED,0,name);
                IMMDevice_Release(d);
            }
            IMMDeviceCollection_Release(list);
        }
        IMMDeviceEnumerator_Release(e);
    }
    return used;
}

// Windows PolicyConfigClient, IPolicyConfig. Fail closed if this optional
// undocumented interface is absent. Preserve the former ID for each role.
typedef HRESULT (STDMETHODCALLTYPE *SetEndpoint)(IUnknown*,PCWSTR,ERole);
static LPWSTR default_id(IMMDeviceEnumerator *e,EDataFlow flow,ERole role) {
    IMMDevice *d=NULL; LPWSTR id=NULL;
    if(SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(e,flow,role,&d))) {
        IMMDevice_GetId(d,&id);IMMDevice_Release(d);
    }
    return id;
}
static int set_default(IMMDeviceEnumerator *e,EDataFlow flow,PCWSTR id) {
    static const GUID cls={0x870af99c,0x171d,0x4f9e,{0xaf,0x0d,0xe6,0x3d,0xf4,0x0c,0x2b,0xc9}};
    static const GUID iid={0xf8679f50,0x850a,0x41cf,{0x9c,0x72,0x43,0x0f,0x29,0x02,0x90,0xc8}};
    IUnknown *policy=NULL;
    if(FAILED(CoCreateInstance(&cls,NULL,CLSCTX_ALL,&iid,(void**)&policy))) return 0;
    SetEndpoint set=((SetEndpoint*)policy->lpVtbl)[13];
    LPWSTR old[3]={0};
    int ok=1,changed=0;
    for(int r=0;r<3;r++) if(!(old[r]=default_id(e,flow,r))) ok=0;
    for(int r=0;ok&&r<3;r++) {
        if(FAILED(set(policy,id,r))) { ok=0;break; }
        changed++;
        LPWSTR now=default_id(e,flow,r);
        ok=now&&!wcscmp(now,id);
        CoTaskMemFree(now);
    }
    if(!ok) for(int r=0;r<changed;r++) set(policy,old[r],r);
    for(int r=0;r<3;r++) CoTaskMemFree(old[r]);
    IUnknown_Release(policy);
    return ok;
}
int wb_devices(HWND owner,POINT pt,int capture,int probe) {
    EDataFlow flow=capture?eCapture:eRender;
    IMMDeviceEnumerator *e=NULL; IMMDeviceCollection *list=NULL;
    HMENU menu=CreatePopupMenu();
    LPWSTR ids[64]={0},cur=NULL;
    UINT count=0,n=0;
    if(SUCCEEDED(CoCreateInstance(&enumerator_class,NULL,CLSCTX_INPROC_SERVER,&enumerator_iid,(void**)&e))) {
        cur=default_id(e,flow,eMultimedia);
        if(SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(e,flow,DEVICE_STATE_ACTIVE,&list))) {
            IMMDeviceCollection_GetCount(list,&count);
            for(UINT i=0;i<count&&n<64;i++) {
                IMMDevice *d=NULL;
                if(FAILED(IMMDeviceCollection_Item(list,i,&d))) continue;
                WCHAR name[256];device_name(d,name);
                if(SUCCEEDED(IMMDevice_GetId(d,&ids[n]))) {
                    AppendMenuW(menu,MF_STRING|(cur&&!wcscmp(cur,ids[n])?MF_CHECKED:0),n+1,name);
                    n++;
                }
                IMMDevice_Release(d);
            }
            IMMDeviceCollection_Release(list);
        }
    }
    if(!probe) {
        if(!n) AppendMenuW(menu,MF_GRAYED,0,L"No available devices");
        int pick=TrackPopupMenu(menu,TPM_RETURNCMD,pt.x,pt.y,0,owner,NULL);
        if(pick>0&&pick<=n&&!set_default(e,flow,ids[pick-1]))
            MessageBoxW(owner,L"Could not confirm all audio roles. Check Windows sound settings.",L"Audio",MB_ICONWARNING);
    }
    for(UINT i=0;i<n;i++) CoTaskMemFree(ids[i]);
    CoTaskMemFree(cur);
    if(e) IMMDeviceEnumerator_Release(e);
    DestroyMenu(menu);
    return n;
}
#include "app_audio.h"
void wb_mixer(HWND owner,POINT pt) {
    ISimpleAudioVolume *levels[64];
    HMENU menu=CreatePopupMenu();
    if(!menu) return;
    HANDLE processes[64]={0};
    int count=session_list(levels,processes,menu,ARRAYSIZE(levels));
    if(!count) AppendMenuW(menu,MF_GRAYED,0,L"No audio sessions on this output");
    int id=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,owner,NULL);
    DestroyMenu(menu);
    if(id>0&&id<=count*4&&id%4==0) route_menu(owner,pt,processes[(id-1)/4]);
    else if(id>0&&id<=count*4) {
        int action=(id-1)%4;
        ISimpleAudioVolume *volume=levels[(id-1)/4];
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
    for(int i=0;i<count;i++) {
        if(processes[i]) CloseHandle(processes[i]);
        ISimpleAudioVolume_Release(levels[i]);
    }
}
