#include "gimbal_keys.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>

// 只订阅此窗口接收的事件，不抓取全局键盘。
enum { WIDTH = 420, HEIGHT = 270 };
static const unsigned long bg = 0x101923, fg = 0xe4eef6, accent = 0x5fe4c2;

static void label(Display *d, Window w, GC gc, int x, int y, unsigned long color, const char *s)
{
    XSetForeground(d,gc,color);
    XDrawString(d,w,gc,x,y,s,(int)strlen(s));
}

static void draw(Display *d, Window w, GC gc, int dry, int focused, enum direction dir)
{
    static const struct { int x,y; const char *name; } key[] = {
        [STOP]  = {0,0,"STOP"},
        [UP]    = {210,102,"UP"},     [DOWN]  = {210,163,"DOWN"},
        [LEFT]  = {123,163,"LEFT"},   [RIGHT] = {297,163,"RIGHT"}
    };
    XClearWindow(d,w);
    label(d,w,gc,20,28,fg,"GIMBAL   /   RS-485   /   9600  8N1");
    label(d,w,gc,20,53,dry ? 0xffc266 : accent,dry ? "DRY RUN" : "LIVE");
    label(d,w,gc,125,53,focused ? fg : 0xffc266,focused ? "Hold an arrow key" : "Click to focus");
    for (int i=UP; i<=RIGHT; ++i) {
        int x=key[i].x, y=key[i].y;
        int active = (int)dir == i;
        XSetForeground(d,gc,active ? accent : 0x293a4d);
        XFillRectangle(d,w,gc,x-39,y-26,78,52);
        int dx=(i==RIGHT)-(i==LEFT), dy=(i==DOWN)-(i==UP);
        XPoint triangle[] = {
            {(short)(x+dx*10), (short)(y+dy*10)},
            {(short)(x-dx*7+dy*10), (short)(y-dy*7+dx*10)},
            {(short)(x-dx*7-dy*10), (short)(y-dy*7-dx*10)}
        };
        XSetForeground(d,gc,active ? bg : fg);
        XFillPolygon(d,w,gc,triangle,3,Convex,CoordModeOrigin);
    }
    label(d,w,gc,20,218,dir == STOP ? fg : accent,key[dir].name);
    label(d,w,gc,20,248,0xadc2d4,"SPACE  Stop       Ctrl+C  Exit");
    XFlush(d);
}

static enum direction arrow(KeySym sym)
{
    switch (sym) {
    case XK_Up: return UP;
    case XK_Down: return DOWN;
    case XK_Right: return RIGHT;
    case XK_Left: return LEFT;
    default: return STOP;
    }
}

static int notify(int sock, unsigned char msg)
{
    return send(sock,&msg,1,MSG_NOSIGNAL) == 1;
}

int gimbal_window(int channel, int dry)
{
    Display *d = XOpenDisplay(":0");
    if (!d) {
        fprintf(stderr,"无法打开主机桌面 :0，请在已登录的图形会话下运行。\n");
        return 1;
    }
    Window w = XCreateSimpleWindow(d,DefaultRootWindow(d),60,60,WIDTH,HEIGHT,0,bg,bg);
    XStoreName(d,w,dry ? "Gimbal / Dry run" : "Gimbal / RS-485");
    XSizeHints hints = {.flags = PMinSize|PMaxSize, .min_width=WIDTH, .max_width=WIDTH,
                         .min_height=HEIGHT, .max_height=HEIGHT};
    XSetWMNormalHints(d,w,&hints);
    Atom wmclose = XInternAtom(d,"WM_DELETE_WINDOW",False);
    XSetWMProtocols(d,w,&wmclose,1);
    XSelectInput(d,w,KeyPressMask|KeyReleaseMask|FocusChangeMask|ExposureMask|StructureNotifyMask);
    Bool detectable = False;
    XkbSetDetectableAutoRepeat(d,True,&detectable);
    GC gc = XCreateGC(d,w,0,NULL);
    XFontStruct *font = XLoadQueryFont(d,"9x15bold");
    if (font) XSetFont(d,gc,font->fid);
#ifdef GIMBAL_PTY_ONLY
    // 自动测试只向自己未映射的测试窗口投递事件，不占用桌面焦点。
    XSync(d,False);
    printf("TEST_WINDOW=%lu\n", w);
    fflush(stdout);
#else
    XMapRaised(d,w);
    XFlush(d);
#endif
    int focused = 0, held[5] = {0};
    enum direction current = STOP;
    int64_t next = 0;
    for (;;) {
        int redraw = 0;
        while (XPending(d)) {
            XEvent ev;
            XNextEvent(d,&ev);
            if (ev.type == DestroyNotify ||
                (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == wmclose)) goto quit;
            if (ev.type == Expose) redraw = 1;
            if (ev.type == FocusIn) { focused = 1; redraw = 1; }
            enum direction before = current;
            if (ev.type == FocusOut || ev.type == UnmapNotify) {
                focused = 0;
                current = STOP;
                redraw = 1;
                memset(held,0,sizeof held);
            }
            if (focused && (ev.type == KeyPress || ev.type == KeyRelease)) {
#ifndef GIMBAL_PTY_ONLY
                if (ev.xkey.send_event) continue;
#endif
                KeySym sym = XLookupKeysym(&ev.xkey,0);
                enum direction dir = arrow(sym);
                if (ev.type == KeyRelease) {
                    // 旧 X 服务器使用相邻的 release / press 对表示自动连发。
                    if (!detectable && XPending(d)) {
                        XEvent n;
                        XPeekEvent(d,&n);
                        if (n.type == KeyPress && n.xkey.time == ev.xkey.time &&
                            n.xkey.keycode == ev.xkey.keycode) continue;
                    }
                    if (dir) held[dir] = 0;
                    if (dir == current) current = STOP;
                } else if ((ev.xkey.state & ControlMask) && (sym == XK_c || sym == XK_C)) {
                    goto quit;
                } else if (sym == XK_space || sym == XK_Escape) {
                    current = STOP;
                } else if (dir && !held[dir]) {
                    held[dir] = 1;
                    current = dir;
                }
            }
            if (before != current) {
                if (!notify(channel,(unsigned char)current)) return 1;
                next = gimbal_ms()+50;
                redraw = 1;
            }
        }
        if (redraw) draw(d,w,gc,dry,focused,current);
        if (current != STOP && gimbal_ms() >= next) {
            if (!notify(channel,(unsigned char)current)) return 1;
            next = gimbal_ms()+50;
        }
        struct pollfd p[] = {{ConnectionNumber(d), POLLIN, 0},{channel, 0, 0}};
        int r = poll(p,2,current == STOP ? 250 : 10);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 || p[1].revents || (p[0].revents & (POLLHUP|POLLERR|POLLNVAL))) return 1;
    }
quit:
    notify(channel,'Q');
    XCloseDisplay(d);
    return 0;
}
