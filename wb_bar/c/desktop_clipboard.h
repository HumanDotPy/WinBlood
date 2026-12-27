// Only the opt-in trial host listens. Blood owns the bounded, in-memory list.
static BOOL listening, clip_pending;
static HMENU clips,clip_pins;
static int clip_count;
static DWORD clip_sequence;

static void stop_clips(void) {
    if(listening) RemoveClipboardFormatListener(control);
    listening=clip_pending=FALSE;
}

uint64_t wb_bar_clip_read(char *dst,size_t cap) {
    if(!listening||testing||!OpenClipboard(control)) return 0;
    int n=0;
    DWORD pid=0;
    HWND owner=GetClipboardOwner();
    if(owner&&owner!=control&&same_desktop(owner,&pid)&&
       !IsClipboardFormatAvailable(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"))&&
       !IsClipboardFormatAvailable(RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"))&&
       !IsClipboardFormatAvailable(RegisterClipboardFormatW(L"CanUploadToCloudClipboard"))&&
       IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE data=GetClipboardData(CF_UNICODETEXT);
        SIZE_T limit=data?GlobalSize(data)/sizeof(WCHAR):0;
        const WCHAR *s=limit&&limit<=8192?GlobalLock(data):NULL;
        if(s) {
            size_t len=wcsnlen(s,limit);
            if(len&&len<limit) n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s,(int)len,dst,(int)cap,NULL,NULL);
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return n;
}

static HGLOBAL clip_text(const char *s,size_t size) {
    if(!size||size>8192) return NULL;
    HGLOBAL block=GlobalAlloc(GMEM_MOVEABLE,(size+1)*sizeof(WCHAR));
    WCHAR *out=block?GlobalLock(block):NULL;
    int ok=out&&convert(s,size,out,(int)size+1);
    if(out) GlobalUnlock(block);
    if(!ok&&block) { GlobalFree(block); return NULL; }
    return block;
}
int32_t wb_bar_clip_copy(const char *s,size_t size) {
    if(!listening||testing) return -1;
    HGLOBAL block=clip_text(s,size);
    if(!block) return -1;
    if(OpenClipboard(control)) {
        if(GetClipboardSequenceNumber()==clip_sequence&&EmptyClipboard()&&SetClipboardData(CF_UNICODETEXT,block)) block=NULL;
        CloseClipboard();
    }
    if(block) { GlobalFree(block); MessageBeep(MB_ICONWARNING); return -1; }
    return 0;
}

int32_t wb_bar_clip_item(const char *s,size_t size,uint8_t pinned) {
    if(!clips) { clips=CreatePopupMenu(); clip_pins=CreatePopupMenu(); }
    if(!clips||!clip_pins||clip_count>=24) return -1;
    WCHAR label[8193];
    if(!convert(s,size,label,8193)) return -1;
    if(wcslen(label)>64) {
        int end=IS_HIGH_SURROGATE(label[63])?63:64;
        label[end]=0x2026; label[end+1]=0;
    }
    for(WCHAR *p=label;*p;p++) {
        if(*p<32) *p=' ';
        if(*p=='&') *p=0xff06;
    }
    UINT flags=MF_STRING|(pinned?MF_CHECKED:0);
    AppendMenuW(clips,flags,100+clip_count,label);
    AppendMenuW(clip_pins,flags,200+clip_count,label);
    clip_count++;
    SecureZeroMemory(label,sizeof(label));
    return 0;
}
uint32_t wb_bar_clip_menu(void) {
    if(!clips) clips=CreatePopupMenu();
    if(clip_pins&&!AppendMenuW(clips,MF_POPUP,(UINT_PTR)clip_pins,L"Pin or unpin")) DestroyMenu(clip_pins);
    if(clip_count) AppendMenuW(clips,MF_SEPARATOR,0,NULL);
    AppendMenuW(clips,MF_STRING,1,listening?L"Stop and clear text history":L"Remember copied text until leaving this desktop");
    clip_sequence=GetClipboardSequenceNumber();
    POINT p={0};
    if(!testing) { GetCursorPos(&p); SetForegroundWindow(current->rail); }
    int action=testing?0:TrackPopupMenu(clips,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,current->rail,NULL);
    DestroyMenu(clips);
    clips=clip_pins=NULL;
    clip_count=0;
    if(action==1) {
        if(listening) stop_clips();
        else if(!(listening=AddClipboardFormatListener(control))) MessageBeep(MB_ICONWARNING);
    }
    return action;
}
