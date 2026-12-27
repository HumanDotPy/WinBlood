#include "../wb_native/c/theme.h"
#include <stdio.h>
int main(void) {
    int remainder=0,total=0;
    for(int i=0;i<8;i++) {
        int n=wb_wheel_steps(&remainder,MAKEWPARAM(0,15));
        if(n!=(i==7)) return 1;
        total+=n;
    }
    if(total!=1||remainder) return 2;
    if(wb_wheel_steps(&remainder,MAKEWPARAM(0,-240))!=-2) return 3;
    if(wb_wheel_steps(&remainder,MAKEWPARAM(0,-70))||
       wb_wheel_steps(&remainder,MAKEWPARAM(0,70))||remainder) return 4;
    if(wb_wheel_steps(&remainder,MAKEWPARAM(0,300))!=2||remainder!=60) return 5;
    puts("Wheel precision, direction reversal, multi-notch and remainder passed.");
    return 0;
}
