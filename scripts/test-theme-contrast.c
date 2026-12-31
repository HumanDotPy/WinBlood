#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include "../wb_native/c/theme.c"
#include <assert.h>
static double lin(BYTE v){double x=v/255.0;return x<=0.04045?x/12.92:pow((x+0.055)/1.055,2.4);}
static double lum(COLORREF c){return .2126*lin(GetRValue(c))+.7152*lin(GetGValue(c))+.0722*lin(GetBValue(c));}
static double contrast(COLORREF a,COLORREF b){double x=lum(a)+.05,y=lum(b)+.05;return x>y?x/y:y/x;}
static void hex(char* out,COLORREF c){sprintf(out,"#%02X%02X%02X",GetRValue(c),GetGValue(c),GetBValue(c));}
int main(void){
    // Default Blood tokens, matching wb_core.ThemeTokens defaults.
    assert(wb_native_palette(1,0x0C0C0E,0x161618,0x222226,0x3B3940,0xF7F5F4,0xB8B4BC,0xDC1F3A,0x22C55E,0xF59E0B,0xEF4444,8,44,0,1,96,0,0));
    char a[8],at[8],hi[8],lo[8],sel[8],selhi[8],panel[8],bg[8];
    hex(a,wb.accent);hex(at,wb.accent_text);hex(hi,wb.accent_hi);hex(lo,wb.accent_lo);hex(sel,wb.selection);hex(selhi,wb.selection_hi);hex(panel,wb.panel);hex(bg,wb.bg);
    printf("Blood tokens: accent %s accent_text %s accent_hi %s accent_lo %s selection %s selection_hi %s panel %s bg %s\n",a,at,hi,lo,sel,selhi,panel,bg);
    printf("contrast: on_accent/base %.2f hi %.2f lo %.2f | accent_text/panel %.2f | text/bg %.2f | muted/panel %.2f\n",contrast(wb.on_accent,wb.accent),contrast(wb.on_accent,wb.accent_hi),contrast(wb.on_accent,wb.accent_lo),contrast(wb.accent_text,wb.panel),contrast(wb.text,wb.bg),contrast(wb.muted,wb.panel));
    fflush(stdout);
    assert(wb.accent==RGB(0xDC,0x1F,0x3A));
    assert(contrast(wb.on_accent,wb.accent)>=4.5 && contrast(wb.on_accent,wb.accent_hi)>=4.5 && contrast(wb.on_accent,wb.accent_lo)>=4.5);
    assert(contrast(wb.accent_text,wb.panel)>=4.5 && contrast(wb.text,wb.bg)>=7.0 && contrast(wb.muted,wb.panel)>=4.5);
    COLORREF old_selection=RGB(63,39,43);
    assert(lum(wb.selection)<lum(old_selection));
    assert(GetRValue(wb.selection)<80 && GetGValue(wb.selection)<80 && GetBValue(wb.selection)<80);
    // Alternate Ruby look stays ruby; derived ink still passes contrast.
    assert(wb_native_palette(1,0x180C10,0x241118,0x321822,0x6B253A,0xFFF1F2,0xFDA4AF,0xFF92A6,0x22C55E,0xF59E0B,0xEF4444,8,44,0,1,96,0,0));
    assert(wb.accent==RGB(0xFF,0x92,0xA6));
    assert(contrast(wb.accent_text,wb.panel)>=4.5 && contrast(wb.on_accent,wb.accent)>=4.5);
    char ruby_ink[8]; hex(ruby_ink,wb.accent_text); printf("Ruby accent preserved: #%02X%02X%02X, derived text %s contrast/panel %.2f\n",GetRValue(wb.accent),GetGValue(wb.accent),GetBValue(wb.accent),ruby_ink,contrast(wb.accent_text,wb.panel));
    // Light Classic retains navy with readable ink.
    assert(wb_native_palette(0,0xC0C0C0,0xD4D0C8,0xFFFFFF,0x808080,0,0x404040,0x000080,0x22C55E,0xF59E0B,0xEF4444,0,44,0,1,96,0,0));
    assert(wb.accent==RGB(0,0,0x80));
    assert(contrast(wb.accent_text,wb.bg)>=4.5 && contrast(wb.text,wb.bg)>=4.5);
    puts("shared palette tokens/contrast: PASS (Blood graphite+crimson, selection darker, Ruby/Classic preserved)");
    return 0;
}
