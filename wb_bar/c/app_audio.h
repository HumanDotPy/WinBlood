#pragma once
#include <roapi.h>
#include <winstring.h>

// Optional Windows mixer ABI. Query only known interface versions. Each
// returned HSTRING belongs to the caller, even during rollback.
typedef HRESULT (STDMETHODCALLTYPE *WriteOutput)(IUnknown*,DWORD,EDataFlow,ERole,HSTRING);
typedef HRESULT (STDMETHODCALLTYPE *ReadOutput)(IUnknown*,DWORD,EDataFlow,ERole,HSTRING*);
typedef struct {
    IUnknown *factory;
    WriteOutput write;
    ReadOutput read;
    DWORD pid;
} OutputPolicy;
static int open_policy(OutputPolicy *p,DWORD pid) {
    static const WCHAR name[]=L"Windows.Media.Internal.AudioPolicyConfig";
    static const GUID versions[]={
        {0xab3d4648,0xe242,0x459f,{0xb0,0x2f,0x54,0x1c,0x70,0x30,0x63,0x24}},
        {0x2a59116d,0x6c4f,0x45e0,{0xa7,0x4f,0x70,0x7e,0x3f,0xef,0x92,0x58}}
    };
    HSTRING class_name=NULL;
    if(!pid||FAILED(WindowsCreateString(name,ARRAYSIZE(name)-1,&class_name))) return 0;
    for(int i=0;i<ARRAYSIZE(versions);i++) {
        if(SUCCEEDED(RoGetActivationFactory(class_name,&versions[i],(void**)&p->factory))) {
            p->pid=pid;
            void **vt=(void**)p->factory->lpVtbl;
            p->write=(WriteOutput)vt[25];
            p->read=(ReadOutput)vt[26];
            break;
        }
    }
    WindowsDeleteString(class_name);
    return p->factory!=NULL;
}
static int output_id(PCWSTR endpoint,HSTRING *id) {
    *id=NULL;
    if(!endpoint) return 1;
    WCHAR path[1024];
    int n=swprintf(path,ARRAYSIZE(path),L"\\\\?\\SWD#MMDEVAPI#%ls#{e6327cad-dcec-4949-ae8a-991e976a79d2}",endpoint);
    return n>0&&n<ARRAYSIZE(path)&&SUCCEEDED(WindowsCreateString(path,n,id));
}
static int same_output(HSTRING a,HSTRING b) {
    return !_wcsicmp(WindowsGetStringRawBuffer(a,NULL),WindowsGetStringRawBuffer(b,NULL));
}
static int set_output(OutputPolicy *p,PCWSTR endpoint) {
    HSTRING original[2]={NULL,NULL},wanted=NULL;
    if(!output_id(endpoint,&wanted)) return 0;
    int ok=1,changed=0;
    for(int role=0;role<2;role++)
        if(FAILED(p->read(p->factory,p->pid,eRender,role,&original[role]))) ok=0;
    for(int role=0;ok&&role<2;role++) {
        if(FAILED(p->write(p->factory,p->pid,eRender,role,wanted))) { ok=0;break; }
        changed++;
        HSTRING current=NULL;
        ok=SUCCEEDED(p->read(p->factory,p->pid,eRender,role,&current))&&same_output(current,wanted);
        WindowsDeleteString(current);
    }
    if(!ok) for(int r=0;r<changed;r++) p->write(p->factory,p->pid,eRender,r,original[r]);
    WindowsDeleteString(original[0]);WindowsDeleteString(original[1]);WindowsDeleteString(wanted);
    return ok;
}
static void route_menu(HWND owner,POINT pt,HANDLE process) {
    OutputPolicy policy={0};
    IMMDeviceEnumerator *e=NULL;
    IMMDeviceCollection *list=NULL;
    HSTRING current=NULL;
    WCHAR *ids[64]={0};
    UINT count=0,used=0;
    HMENU menu=CreatePopupMenu();
    int error=1;
    if(!menu||!process||WaitForSingleObject(process,0)!=WAIT_TIMEOUT||
       !open_policy(&policy,GetProcessId(process))||
       FAILED(policy.read(policy.factory,policy.pid,eRender,eMultimedia,&current))||
       FAILED(CoCreateInstance(&enumerator_class,NULL,CLSCTX_INPROC_SERVER,&enumerator_iid,(void**)&e))||
       FAILED(IMMDeviceEnumerator_EnumAudioEndpoints(e,eRender,DEVICE_STATE_ACTIVE,&list))||
       FAILED(IMMDeviceCollection_GetCount(list,&count))) goto done;
    int marked=WindowsIsStringEmpty(current);
    AppendMenuW(menu,MF_STRING|(marked?MF_CHECKED:0),1,L"Follow Windows default");
    for(UINT i=0;i<count&&used<ARRAYSIZE(ids);i++) {
        IMMDevice *d=NULL;
        if(FAILED(IMMDeviceCollection_Item(list,i,&d))) continue;
        if(SUCCEEDED(IMMDevice_GetId(d,&ids[used]))) {
            HSTRING key=NULL;
            WCHAR name[256];device_name(d,name);
            int match=output_id(ids[used],&key)&&same_output(current,key);
            marked|=match;
            AppendMenuW(menu,MF_STRING|(match?MF_CHECKED:0),used+2,name);
            WindowsDeleteString(key);
            used++;
        }
        IMMDevice_Release(d);
    }
    if(!marked) AppendMenuW(menu,MF_GRAYED,0,L"Current output is disconnected");
    int pick=TrackPopupMenu(menu,TPM_RETURNCMD,pt.x,pt.y,0,owner,NULL);
    if(!pick) { error=0;goto done; }
    if(pick>used+1||WaitForSingleObject(process,0)!=WAIT_TIMEOUT) goto done;
    PCWSTR endpoint=pick==1?NULL:ids[pick-2];
    if(endpoint) {
        IMMDevice *d=NULL;DWORD state=0;
        if(FAILED(IMMDeviceEnumerator_GetDevice(e,endpoint,&d))) goto done;
        IMMDevice_GetState(d,&state);
        IMMDevice_Release(d);
        if(!(state&DEVICE_STATE_ACTIVE)) goto done;
    }
    error=!set_output(&policy,endpoint);
done:
    if(menu) DestroyMenu(menu);
    for(UINT i=0;i<used;i++) CoTaskMemFree(ids[i]);
    if(list) IMMDeviceCollection_Release(list);
    if(e) IMMDeviceEnumerator_Release(e);
    if(policy.factory) IUnknown_Release(policy.factory);
    WindowsDeleteString(current);
    if(error) MessageBoxW(owner,L"Could not confirm this app's output. Check the device and Windows volume mixer.",L"App audio",MB_ICONWARNING);
}
