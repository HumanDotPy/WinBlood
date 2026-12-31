#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include "../wb_native/c/theme.c"
#include <assert.h>
static double lin(BYTE v){double x=v/255.0;return x<=0.04045?x/12.92:pow((x+0.055)/1.055,2.4);}
static double lum(COLORREF c){return .2126*lin(GetRValue(c))+.7152*lin(GetGValue(c))+.0722*lin(GetBValue(c));}
static double contrast(COLORREF a,COLORREF b){double x=lum(a)+.05,y=lum(b)+.05;return x>y?x/y:y/x;}
static double min5(COLORREF a,COLORREF b,COLORREF c,COLORREF d,COLORREF e){
    double w=contrast(a,b);
    if(contrast(a,c)<w)w=contrast(a,c); if(contrast(a,d)<w)w=contrast(a,d);
    if(contrast(a,e)<w)w=contrast(a,e); return w;
}
static const uint64_t dark_roles[28]={
    0x121211,0x171616,0x1C1B1A,0x242322,0x181716,0x171616,0x1C1B1A,0x1C1A1A,
    0x363534,0x6B6968,0xF5F4F4,0x929190,0x5E5E5D,0xDC1F3A,0xD00431,0xC1002B,
    0xFF555D,0xFFFFFF,0x33201F,0xDC1F3A,0xFF555D,0xFF555D,0x1CAD6C,0x222A23,
    0xBB8E00,0x2C271E,0xEE7E3A,0x372921
};
static const uint64_t light_roles[28]={
    0xE9E8E8,0xF4F1F1,0xFCF9F8,0xFFFEFD,0xF4F2F2,0xF3F1F0,0xFCF9F9,0xFCF9F8,
    0xD0CCCC,0x7D7A79,0x272626,0x5B5959,0x9D9B9B,0xDC1F3A,0xD51134,0xCA002E,
    0xBF002B,0xFFFFFF,0xFDE5E3,0xDC1F3A,0xBF002B,0xBF002B,0x00691F,0xE6EBE2,
    0x745C00,0xEBE6DD,0xA54600,0xF5E8E2
};
static const uint64_t material[3]={8,10,12};
static void check_role_set(const uint64_t *r,int dark){
    assert(wb_native_theme_roles(r,28,material,3,dark?1:0,44,0,1,96,0,0,0,0));
    assert(wb.role_mode==1 && wb.dark==dark && wb.accent_mode==0);
    assert(wb.accent==color(r[13]) && wb.accent_text==color(r[16]) && wb.on_accent==color(r[17]));
    assert(min5(wb.text,wb.bg,wb.surface,wb.panel,wb.raised)>=7.0 && contrast(wb.text,wb.selection)>=7.0);
    assert(min5(wb.muted,wb.bg,wb.surface,wb.panel,wb.raised)>=4.5 && contrast(wb.muted,wb.selection)>=4.5);
    assert(min5(wb.accent_text,wb.bg,wb.surface,wb.panel,wb.raised)>=4.5 && contrast(wb.accent_text,wb.selection)>=4.5);
    assert(contrast(wb.on_accent,wb.accent)>=4.5 && contrast(wb.on_accent,wb.accent_hi)>=4.5 && contrast(wb.on_accent,wb.accent_lo)>=4.5 && contrast(wb.on_accent,wb.accent_pressed)>=4.5);
    assert(contrast(wb.border_control,wb.bg)>=3.0 && contrast(wb.border_control,wb.surface)>=3.0 && contrast(wb.border_control,wb.panel)>=3.0);
    assert(contrast(wb.border,wb.panel)>=1.3);
    assert(min5(wb.focus_ring,wb.bg,wb.surface,wb.panel,wb.raised)>=3.0);
    assert(contrast(wb.selection_rail,wb.selection)>=3.0 && contrast(wb.selection_rail,wb.panel)>=3.0);
    assert(contrast(wb.accent,wb.panel)>=3.0 && contrast(wb.accent,wb.bg)>=3.0 && contrast(wb.accent,wb.surface)>=3.0);
    assert(contrast(wb.ok,wb.ok_bg)>=4.5 && contrast(wb.warn,wb.warn_bg)>=4.5 && contrast(wb.error,wb.error_bg)>=4.5);
    assert(wb.radius==8 && wb.radius_panel==10 && wb.radius_window==12);
}
static void check_custom(const uint64_t *base,int dark,uint64_t raw){
    assert(wb_native_theme_roles(base,28,material,3,dark?1:0,44,0,1,96,0,0,1,raw));
    assert(wb.accent_mode==1 && wb.role_mode==1);
    /* contrast-aware fill for custom accent: boundary >=3 and best text choice >=4.5 on all fill states */
    assert(contrast(wb.accent,wb.panel)>=3.0 && contrast(wb.accent,wb.bg)>=3.0 && contrast(wb.accent,wb.surface)>=3.0);
    assert(contrast(wb.on_accent,wb.accent)>=4.5 && contrast(wb.on_accent,wb.accent_hi)>=4.5 && contrast(wb.on_accent,wb.accent_lo)>=4.5 && contrast(wb.on_accent,wb.accent_pressed)>=4.5);
    assert(min5(wb.accent_text,wb.bg,wb.surface,wb.panel,wb.raised)>=4.5 && contrast(wb.accent_text,wb.selection)>=4.5);
    assert(min5(wb.focus_ring,wb.bg,wb.surface,wb.panel,wb.raised)>=3.0);
    assert(contrast(wb.selection_rail,wb.selection)>=3.0 && contrast(wb.selection_rail,wb.panel)>=3.0);
}
int main(void){
    check_role_set(dark_roles,1);
    check_role_set(light_roles,0);
    char f[8],ink[8],on[8];
    sprintf(f,"#%02X%02X%02X",GetRValue(wb.accent),GetGValue(wb.accent),GetBValue(wb.accent));
    sprintf(ink,"#%02X%02X%02X",GetRValue(wb.accent_text),GetGValue(wb.accent_text),GetBValue(wb.accent_text));
    sprintf(on,"#%02X%02X%02X",GetRValue(wb.on_accent),GetGValue(wb.on_accent),GetBValue(wb.on_accent));
    printf("explicit light roles: fill %s ink %s on %s text/bg %.2f muted/panel %.2f border-control/panel %.2f\n",
           f,ink,on,contrast(wb.text,wb.bg),contrast(wb.muted,wb.panel),contrast(wb.border_control,wb.panel));
    uint64_t raws[]={0x112233,0xFF9C32,0x00C37A,0x8B2BE2,0xFEFEFE,0x101010,0x0077CC,0xDC1F3A};
    for(int i=0;i<8;i++){ check_custom(dark_roles,1,raws[i]); check_custom(light_roles,0,raws[i]); }
    printf("custom accent derivation: PASS (8 raw inputs x dark/light; boundary, on-accent, ink, focus, selection)\n");
    /* System accent path reads HKCU only; it never writes or changes settings. */
    assert(wb_native_theme_roles(dark_roles,28,material,3,1,44,0,1,96,0,0,2,0));
    assert(wb.accent_mode==2 && wb.system_accent && contrast(wb.accent,wb.panel)>=3.0);
    assert(wb_native_theme_roles(light_roles,28,material,3,0,44,0,1,96,0,0,2,0));
    assert(wb.accent_mode==2 && contrast(wb.accent,wb.panel)>=3.0 && contrast(wb.on_accent,wb.accent)>=4.5);
    printf("system accent roles: PASS (HKCU read-only)\n");
    puts("theme role contrast + custom accent: PASS");
    return 0;
}
