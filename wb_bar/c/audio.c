// Endpoint access happens only on an explicit quick-settings interaction.
#define COBJMACROS
#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>

static const GUID enumerator_class={0xbcde0395,0xe52f,0x467c,{0x8e,0x3d,0xc4,0x57,0x92,0x91,0x69,0x2e}};
static const GUID enumerator_iid={0xa95664d2,0x9614,0x4f35,{0xa7,0x46,0xde,0x8d,0xb6,0x36,0x17,0xe6}};
static const GUID volume_iid={0x5cdf2c82,0x841e,0x4546,{0x97,0x22,0x0c,0xf7,0x40,0x78,0x22,0x9a}};

int wb_audio(int step,BOOL *muted) {
    IMMDeviceEnumerator *enumerator=NULL;
    IMMDevice *device=NULL;
    IAudioEndpointVolume *level=NULL;
    float value=0;
    int result=-1;
    if(FAILED(CoCreateInstance(&enumerator_class,NULL,CLSCTX_INPROC_SERVER,
            &enumerator_iid,(void**)&enumerator))) goto done;
    if(FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator,eRender,eMultimedia,&device))) goto done;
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
