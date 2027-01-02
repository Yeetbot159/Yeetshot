"""Game-free monitor policy, Windows placement and SDL2/3 call-order fixtures. No window or game.

Compile only when authorized: python -I -B tests/test_fullscreen_monitor_platform.py --cc clang
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT / "tests"))
from srccut import block
sys.path.insert(0, str(Path(__file__).resolve().parent))
from menu_model_fixture import renderer_text   # noqa: E402

BASE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#define CHECK(x) do {if(!(x)){fprintf(stderr,"FAIL %d %s\n",__LINE__,#x);exit(1);}}while(0)
static void hos_log(const char *s,...) {(void)s;}
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int locked;
static void AcquireSRWLockExclusive(SRWLOCK *p){(void)p;CHECK(!locked);locked=1;}
static void ReleaseSRWLockExclusive(SRWLOCK *p){(void)p;CHECK(locked);locked=0;}
static void AcquireSRWLockShared(SRWLOCK *p){AcquireSRWLockExclusive(p);}
static void ReleaseSRWLockShared(SRWLOCK *p){ReleaseSRWLockExclusive(p);}
const char *hos_options_file(void){return "";}
int game_setting_line(const char *k,char *o,size_t c){(void)k;(void)o;(void)c;return 0;}   /* (the game's lines: none) */
int game_setting_by_run(const char *k){(void)k;return 0;}
#include "game_settings.h"
static int settings_reads;   /* (how often the host read the game's settings: the screen's shape must come before) */
const LsSettings *game_settings_at_start(void){settings_reads++;return 0;}   /* (the start's snapshot: none, every field its otherwise) */
'''

POLICY = r'''
int main(void) {
    monitor_loaded=1;
    MkwVkMonitor list[3]={{"key:A","Panel",1920,1080,HOS_MONITOR_PRIMARY|HOS_MONITOR_CURRENT},
                         {"key:B","Panel",2560,1440,0},{"key:C","Third",3840,2160,0}};
    char checked[512];
    CHECK(hos_monitor_copy_id(checked,sizeof checked,"key:B"));
    CHECK(!hos_monitor_copy_id(checked,sizeof checked,"bad\nkey"));
    CHECK(!hos_monitor_copy_id(checked,3,"long"));
    hos_monitor_publish(list,3,0); hos_monitor_select("key:B"); monitor_start=1;
    int w,h; CHECK(hos_monitor_screen_size(&w,&h) && w==2560 && h==1440);
    monitor_start=0; CHECK(hos_monitor_screen_size(&w,&h) && w==1920);
    monitor_start=1; hos_monitor_publish(list,3,1);
    CHECK(hos_monitor_screen_size(&w,&h) && w==1920); /* actual window wins after creation */
    MkwVkMonitor temp=list[0];list[0]=list[1];list[1]=temp;
    CHECK(hos_monitor_find(list,3,"key:B")==0); /* persistence isn't an index */
    strcpy(list[2].id,"key:B"); CHECK(hos_monitor_find(list,3,"key:B")==-1);
    hos_monitor_publish(list+1,1,0); /* selected display disappeared */
    CHECK(hos_monitor_screen_size(&w,&h) && w==1920);
    char want[512];hos_monitor_wanted(want);CHECK(!strcmp(want,"key:B"));
    CHECK(hos_monitor_count()==1 && !hos_monitor_info(1,&temp));
    CHECK(hos_monitor_info(0,&temp) && temp.width==1920);
    hos_monitor_select("");hos_monitor_wanted(want);CHECK(!*want);
    puts("fullscreen monitor policy passed");return 0;
}
'''

# The screen's shape is known before the game's settings are first read (an older file's Aspect ratio migrates to it):
# the main monitor's size reads no setting, the saved monitor's size then does.
STARTUP = r'''
int main(void) {
    MkwVkMonitor list[2]={{"key:A","Panel",1920,1200,HOS_MONITOR_PRIMARY},{"key:B","Wide",3440,1440,0}};
    hos_monitor_publish(list,2,0);
    int w=0,h=0;
    CHECK(hos_monitor_main_size(&w,&h) && w==1920 && h==1200);
    CHECK(!monitor_loaded && settings_reads==0);
    CHECK(hos_monitor_screen_size(&w,&h) && monitor_loaded && settings_reads>0);
    puts("fullscreen monitor startup order passed");return 0;
}
'''

WINDOWS = r'''
typedef int LONG;
typedef void *HWND;
typedef int HMONITOR;
typedef struct {int left,top,right,bottom;} RECT;
typedef struct {unsigned cbSize; RECT rcMonitor;} MONITORINFO;
typedef struct {unsigned length; RECT rect;} WINDOWPLACEMENT;
#define WS_OVERLAPPEDWINDOW 0x00CF0000   /* (the real bits: fullscreen_style.h names the caption's among them) */
#define GWL_STYLE 0
#define HWND_TOP ((void *)1)
#define SWP_NOOWNERZORDER 1
#define SWP_FRAMECHANGED 2
#define SWP_NOMOVE 4
#define SWP_NOSIZE 8
#define SWP_NOZORDER 16
#define MONITOR_DEFAULTTONEAREST 0
static int fullscreen,mouse_captured,clipped,placements,position_fail,restore_fail;
static int framed,framed_fullscreen,plain_calls,plain_on;   /* (HOS_FULLSCREEN_FRAMED's mode, and the frame's look asked of the desktop) */
static int fullscreen_framed(void){return framed;}
static void fullscreen_frame_plain(HWND w,int on){(void)w;plain_calls++;plain_on=on;}
typedef void *HANDLE;
static HANDLE prop;   /* (the window's one property: HOS_FS_FRAMED_PROP) */
static int prop_fail,frame_changes;
static int SetPropA(HWND w,const char *n,HANDLE v){(void)w;CHECK(!strcmp(n,HOS_FS_FRAMED_PROP));if(prop_fail)return 0;prop=v;return 1;}
static HANDLE RemovePropA(HWND w,const char *n){(void)w;CHECK(!strcmp(n,HOS_FS_FRAMED_PROP));HANDLE old=prop;prop=0;return old;}
static LONG style=WS_OVERLAPPEDWINDOW;
static RECT position={20,30,1300,750};
static const RECT rects[2]={{0,0,1920,1080},{-2560,0,0,1440}};
static WINDOWPLACEMENT windowed_place;
static MkwVkMonitor window_monitors[2]={{"one","One",1920,1080,0},{"two","Two",2560,1440,0}};
static HMONITOR window_monitor_handles[2]={1,2};
static int window_monitor_count=2;
static void refresh_monitors(void){}
static LONG GetWindowLongA(HWND w,int k){(void)w;(void)k;return style;}
static LONG SetWindowLongA(HWND w,int k,LONG s){(void)w;(void)k;LONG old=style;style=s;return old;}
static HMONITOR MonitorFromWindow(HWND w,int k){(void)w;(void)k;return 1;}
static int GetMonitorInfoA(HMONITOR m,MONITORINFO *mi){if(m<1||m>2)return 0;mi->rcMonitor=rects[m-1];return 1;}
static int GetWindowPlacement(HWND w,WINDOWPLACEMENT *p){(void)w;placements++;p->rect=position;return 1;}
static int SetWindowPlacement(HWND w,const WINDOWPLACEMENT *p){(void)w;if(restore_fail)return 0;position=p->rect;return 1;}
static int GetWindowRect(HWND w,RECT *r){(void)w;*r=position;return 1;}
static int EqualRect(const RECT *a,const RECT *b){return !memcmp(a,b,sizeof *a);}
static unsigned long GetLastError(void){return 5;}
static int SetWindowPos(HWND w,HWND z,int x,int y,int width,int height,int flags){
    (void)w;(void)z;if(position_fail)return 0;
    if(flags&SWP_FRAMECHANGED)frame_changes++;
    if(!(flags&SWP_NOMOVE)){position.left=x;position.top=y;}
    if(!(flags&SWP_NOSIZE)){position.right=x+width;position.bottom=y+height;}return 1;
}
static void mouse_capture(HWND w,int on){(void)w;mouse_captured=on;clipped++;}
'''
WINDOWS_MAIN = r'''
int main(void){
    monitor_loaded=1;
    RECT initial=position;
    hos_monitor_select("two");mouse_captured=1;
    set_fullscreen((void *)1,1);CHECK(fullscreen && position.left==-2560 && placements==1 && clipped==2);
    hos_monitor_select("one");set_fullscreen((void *)1,1);
    CHECK(fullscreen && position.left==0 && placements==1); /* don't overwrite windowed placement */
    restore_fail=1;set_fullscreen((void *)1,0);CHECK(fullscreen && style==0);
    restore_fail=0;set_fullscreen((void *)1,0);CHECK(!fullscreen && EqualRect(&position,&initial));
    position_fail=1;set_fullscreen((void *)1,1);CHECK(!fullscreen && style==WS_OVERLAPPEDWINDOW);
    position_fail=0;CHECK(plain_calls==0);   /* (the plain window never asks the desktop for anything) */
    /* HOS_FULLSCREEN_FRAMED=1: the caption's bits stay, the sizing frame and the maximize box go, never maximized; the
       window is the monitor's rectangle all the same, and leaving gives the whole frame and the placement back */
    framed=1;style=WS_OVERLAPPEDWINDOW|HOS_FS_MAXIMIZE_BIT;
    set_fullscreen((void *)1,1);
    CHECK(fullscreen && style==HOS_FS_CAPTION_BITS && position.left==0 && position.right==1920 && position.bottom==1080);
    CHECK(plain_calls==1 && plain_on==1 && framed_fullscreen==1 && hos_fullscreen_no_frame_area(fullscreen,framed_fullscreen,0));
    CHECK(!hos_fullscreen_no_frame_area(fullscreen,framed_fullscreen,1));   /* (minimized: Windows' own, a client area of nothing) */
    /* the Insert menu's row tells fullscreen by the style: the caption is there, the mark says fullscreen */
    CHECK(prop && hos_fullscreen_shown(style,0x00C00000,prop!=0) && !hos_fullscreen_shown(style,0x00C00000,0));
    hos_monitor_select("two");set_fullscreen((void *)1,1);   /* (a move while fullscreen keeps the style) */
    CHECK(fullscreen && style==HOS_FS_CAPTION_BITS && position.left==-2560);
    set_fullscreen((void *)1,0);
    CHECK(!fullscreen && (style&WS_OVERLAPPEDWINDOW)==WS_OVERLAPPEDWINDOW && plain_on==0);
    CHECK(!prop && !hos_fullscreen_shown(style,0x00C00000,prop!=0));   /* (a window again: the mark is gone) */
    framed=1;set_fullscreen((void *)1,1);restore_fail=1;set_fullscreen((void *)1,0);
    CHECK(fullscreen && prop && framed_fullscreen && style==HOS_FS_CAPTION_BITS);restore_fail=0;   /* (leaving failed: still fullscreen, still marked) */
    set_fullscreen((void *)1,0);CHECK(!fullscreen && !prop);
    CHECK(hos_fullscreen_shown(0,0x00C00000,0));   /* (the plain fullscreen window: no caption) */
    CHECK(!framed_fullscreen && !hos_fullscreen_no_frame_area(fullscreen,framed_fullscreen,0));   /* (a window again: its frame has its area) */
    position_fail=1;style=WS_OVERLAPPEDWINDOW;set_fullscreen((void *)1,1);
    CHECK(!fullscreen && style==WS_OVERLAPPEDWINDOW && !prop && !framed_fullscreen);position_fail=0;   /* (a window still: never marked) */
    /* the mark refused: the plain fullscreen window, which the row reads by its style, and its frame worked out again */
    prop_fail=1;frame_changes=0;set_fullscreen((void *)1,1);
    CHECK(fullscreen && !prop && style==0 && frame_changes==2 && hos_fullscreen_shown(style,0x00C00000,0));
    CHECK(!framed_fullscreen);   /* (the plain window: the window procedure gives it no framed answers) */
    prop_fail=0;set_fullscreen((void *)1,0);CHECK(!fullscreen && !prop);
    CHECK(!hos_fullscreen_no_frame_area(1,0,0) && !hos_fullscreen_no_frame_area(0,1,0));
    /* the window menu's Move, Size and Maximize, and Restore unless minimized: refused only while framed and fullscreen */
    CHECK(hos_fullscreen_refuses_command(1,1,0,0xF012) && hos_fullscreen_refuses_command(1,1,0,0xF001) &&
          hos_fullscreen_refuses_command(1,1,0,0xF030) && hos_fullscreen_refuses_command(1,1,0,0xF120));
    CHECK(!hos_fullscreen_refuses_command(1,1,1,0xF120) && !hos_fullscreen_refuses_command(1,1,0,0xF020) &&
          !hos_fullscreen_refuses_command(1,1,0,0xF060) && !hos_fullscreen_refuses_command(1,1,0,0xF140));
    CHECK(!hos_fullscreen_refuses_command(0,1,0,0xF010) && !hos_fullscreen_refuses_command(1,0,0,0xF030));
    puts("fullscreen monitor Windows placement passed");return 0;
}
'''

SDL = r'''
static int version=3,positioned,entered,synced,mode_fail,last_x,last_y,actual_fullscreen;
static struct {void *GetWindowPosition,*SetWindowPosition,*SetWindowFullscreen,*SyncWindow;} f;
#define CALL(type,fn) ((type)f.fn)
static _Bool position3(void *w,int x,int y){(void)w;positioned++;last_x=x;last_y=y;return 0;} /* Wayland windowed Unsupported */
static int pending_display=-1,active_display=-1,enter_fail;
static void position2(void *w,int x,int y){
    (void)position3(w,x,y);
    if ((x&0xffff0000)==0x2fff0000) pending_display=x&0xffff;
    /* SDL2 only changes saved windowed placement while fullscreen. */
}
static _Bool full3(void *w,_Bool on){(void)w;entered++;CHECK(positioned);if(!mode_fail)actual_fullscreen=on;return !mode_fail;}
static int full2(void *w,uint32_t flags){
    (void)w;entered++;
    if(mode_fail || (flags && enter_fail))return -1;
    if(actual_fullscreen==(flags!=0))return 0; /* SDL2's unchanged-flags early return. */
    actual_fullscreen=flags!=0;
    if(flags)active_display=pending_display;
    return 0;
}
static _Bool get3(void *w,int *x,int *y){(void)w;*x=20;*y=30;return 1;}
static void get2(void *w,int *x,int *y){
    (void)w; *x=actual_fullscreen?1000*(active_display+1):last_x;
    *y=actual_fullscreen?200:last_y;
} /* Recapturing a later fullscreen or failed-entry position must not pass restoration. */
static _Bool sync3(void *w){(void)w;synced++;return 1;}
static int hos_sdl_is_fullscreen(void *w){(void)w;return actual_fullscreen;}
'''
SDL_MAIN = r'''
int main(void){
    f.GetWindowPosition=(void *)get3;f.SetWindowPosition=(void *)position3;
    f.SetWindowFullscreen=(void *)full3;f.SyncWindow=(void *)sync3;
    CHECK(hos_sdl_fullscreen_target((void *)1,1,7));
    CHECK(last_x==(0x2fff0000|7) && entered==1 && synced==1);
    CHECK(hos_sdl_fullscreen_target((void *)1,1,8)); /* retarget doesn't replace saved windowed location */
    CHECK(hos_sdl_fullscreen_target((void *)1,0,UINT32_MAX) && last_x==20 && last_y==30);
    CHECK(!hos_sdl_fullscreen_target((void *)1,1,0x10000));
    mode_fail=1;CHECK(!hos_sdl_fullscreen_target((void *)1,1,3));mode_fail=0;
    CHECK(hos_sdl_fullscreen_target((void *)1,0,UINT32_MAX) && last_x==20 && last_y==30);
    version=2;f.GetWindowPosition=(void *)get2;f.SetWindowPosition=(void *)position2;
    f.SetWindowFullscreen=(void *)full2;
    CHECK(hos_sdl_fullscreen_target((void *)1,1,0)); /* SDL2 display index zero is a real target */
    CHECK(last_x==0x2fff0000 && active_display==0);
    CHECK(hos_sdl_fullscreen_target((void *)1,1,1) && active_display==1 && actual_fullscreen);
    int before_position=positioned;
    mode_fail=1;
    CHECK(!hos_sdl_fullscreen_target((void *)1,1,2));
    CHECK(actual_fullscreen && active_display==1 && positioned==before_position);
    mode_fail=0;enter_fail=1;
    CHECK(!hos_sdl_fullscreen_target((void *)1,1,2) && !actual_fullscreen);
    enter_fail=0;
    CHECK(hos_sdl_fullscreen_target((void *)1,1,2) && active_display==2);
    CHECK(hos_sdl_fullscreen_target((void *)1,0,UINT32_MAX) && last_x==20 && last_y==30);
    puts("fullscreen monitor SDL call order passed");return 0;
}
'''


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc",default="clang")
    args=p.parse_args()
    common=(ROOT/"host/fullscreen_monitor.c").read_text(encoding="utf-8").replace('#include "hos.h"',"").replace('#include <windows.h>',"")
    windows=(ROOT/"host/display.c").read_text(encoding="utf-8")
    sdl=(ROOT/"host/hos_sdl.c").read_text(encoding="utf-8")
    for symbol in ("SDL_GetDisplays","SDL_GetNumVideoDisplays","SDL_GetDisplayName","SDL_SetWindowPosition"):
        assert symbol in sdl, symbol
    assert "same==1 && token<=0xffff" in block(sdl,"int hos_sdl_monitor_list(")
    main_c=(ROOT/"host/hos_main.c").read_text(encoding="utf-8")
    shape=main_c.index("hos_screen_ratio = sh > 0")
    assert main_c.index("hos_monitor_main_size(&sw,&sh)")<shape<main_c.index("hos_monitor_screen_size(&sw,&sh)"), \
        "the screen's shape is set from the main monitor before the settings (and the saved monitor) are read"
    sdl_init=(ROOT/"host/posix/display_sdl.c").read_text(encoding="utf-8")
    shape=sdl_init.index("hos_screen_ratio = (float)mw / (float)mh")
    assert sdl_init.index("hos_monitor_main_size(&mw, &mh)")<shape<sdl_init.index("hos_monitor_load();\n    if (hos_monitor_screen_size"), \
        "Linux: the SDL init sets the screen's shape before it first reads the settings"
    assert "if (hos_screen_ratio <= 0.0f)" in main_c, "the game's start keeps the shape the SDL init set"
    for name,text in (("display.c",windows),("posix/display_sdl.c",(ROOT/"host/posix/display_sdl.c").read_text(encoding="utf-8"))):
        assert "hos_monitor_load" not in block(text,"void hos_monitor_prepare("), name+": preparing the monitors reads no setting"
    cases={"policy":BASE+common+POLICY,"startup":BASE+common+STARTUP,
           "windows":BASE+common+'#include "fullscreen_style.h"\n'+WINDOWS+block(windows,"static HMONITOR fullscreen_target(")+block(windows,"static void set_fullscreen(")+WINDOWS_MAIN,
           "sdl":BASE+'#include "fullscreen_monitor.h"\n'+SDL+block(sdl,"int hos_sdl_fullscreen_target(")+SDL_MAIN}
    with tempfile.TemporaryDirectory(prefix="fullscreen-monitor-") as temp:
        for name,source in cases.items():
            path=Path(temp)/(name+".c")
            exe=Path(temp)/(name+(".exe" if sys.platform=="win32" else ""))
            path.write_text(source,encoding="utf-8")
            subprocess.run([args.cc,"-std=c11","-Wall","-Wextra","-I",str(ROOT/"host"),str(path),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
        # (the window procedure's two uses of the rules are not run here: each must be there as written, or the framed
        # window has a frame's area inside the monitor (a smaller picture), or its window menu moves it)
        import re
        code=lambda text: re.sub(r"/\*.*?\*/|//[^\n]*","",text,flags=re.S)   # (comments out: a commented-out guard is no guard)
        proc=code(block(windows,"static LRESULT CALLBACK wndproc("))
        for anchor in ("if (fullscreen && framed_fullscreen && hos_fullscreen_no_frame_area(1, 1, IsIconic(w))) return 0;",
                       "if (fullscreen && framed_fullscreen && hos_fullscreen_refuses_command(1, 1, IsIconic(w), (unsigned long)wp)) return 0;"):
            assert proc.count(anchor)==1, "host/display.c wndproc no longer has: "+anchor
        assert proc.index("case WM_NCCALCSIZE:")<proc.index("hos_fullscreen_no_frame_area(")<proc.index("case WM_ERASEBKGND:")
        assert proc.index("case WM_SYSCOMMAND:")<proc.index("hos_fullscreen_refuses_command(")<proc.index("case WM_INPUT:")
        # (framed is the default: unset is on, only a value that is off turns it off)
        assert code(block(windows,"static int fullscreen_framed(")).count('env_on_or("HOS_FULLSCREEN_FRAMED", 1)')==1,             "host/display.c fullscreen_framed no longer reads HOS_FULLSCREEN_FRAMED as on by default"
        # (the Insert menu's Fullscreen row: it must read the mark, or a framed fullscreen run saves fullscreen=0)
        tick=code(block(renderer_text(),"void fullscreen_tick() {"))
        for anchor in ("GetPropA(main_window, HOS_FS_FRAMED_PROP) != nullptr",
                       "hos_fullscreen_shown(GetWindowLongA(main_window, GWL_STYLE), WS_CAPTION, framed)"):
            assert tick.count(anchor)==1, "gpu/vk/vk_menu.cpp fullscreen_tick no longer has: "+anchor
        # (the negative control: set_fullscreen with the plain style in place of the rule must fail the framed checks)
        rule="(LONG)hos_fullscreen_style(style,WS_OVERLAPPEDWINDOW,framed)"
        assert cases["windows"].count(rule)==1, "set_fullscreen no longer takes its style from hos_fullscreen_style"
        path=Path(temp)/"windows_plain.c"
        exe=Path(temp)/("windows_plain"+(".exe" if sys.platform=="win32" else ""))
        path.write_text(cases["windows"].replace(rule,"(style&~WS_OVERLAPPEDWINDOW)"),encoding="utf-8")
        subprocess.run([args.cc,"-std=c11","-w","-I",str(ROOT/"host"),str(path),"-o",str(exe)],check=True)
        broken=subprocess.run([str(exe)],capture_output=True,text=True)
        assert broken.returncode!=0 and "FAIL" in broken.stderr, "the plain style passed the framed fullscreen checks"


if __name__=="__main__":
    main()
