#ifndef OPENATM_RETRO_X11_H
#define OPENATM_RETRO_X11_H

#include <X11/Xlib.h>
#include <X11/Xutil.h>

struct retro_x11 {
    void *lib;
    Display *display;
    Window window;
    Atom wm_delete;
    int (*pending)(Display *);
    int (*next_event)(Display *, XEvent *);
    int (*close)(Display *);
};

static bool retro_x11_open(struct retro_x11 *x)
{
    x->lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!x->lib) return false;
    Display *(*open_display)(const char *) = dlsym(x->lib, "XOpenDisplay");
    x->close = dlsym(x->lib, "XCloseDisplay");
    x->next_event = dlsym(x->lib, "XNextEvent");
    x->pending = dlsym(x->lib, "XPending");
    if (!open_display || !x->close || !x->next_event || !x->pending) return false;
    x->display = open_display(NULL);
    return x->display != NULL;
}

static bool retro_x11_window(struct retro_x11 *x, long visual, unsigned width, unsigned height)
{
    XVisualInfo *(*get_visual)(Display *, long, XVisualInfo *, int *) = dlsym(x->lib, "XGetVisualInfo");
    Colormap (*create_colormap)(Display *, Window, Visual *, int) = dlsym(x->lib, "XCreateColormap");
    Window (*create_window)(Display *, Window, int, int, unsigned, unsigned, unsigned,
                            int, unsigned, Visual *, unsigned long, XSetWindowAttributes *) =
        dlsym(x->lib, "XCreateWindow");
    int (*free_info)(void *) = dlsym(x->lib, "XFree");
    Atom (*intern_atom)(Display *, const char *, Bool) = dlsym(x->lib, "XInternAtom");
    Status (*wm_protocols)(Display *, Window, Atom *, int) = dlsym(x->lib, "XSetWMProtocols");
    int (*name)(Display *, Window, const char *) = dlsym(x->lib, "XStoreName");
    int (*map)(Display *, Window) = dlsym(x->lib, "XMapWindow");
    int (*sync)(Display *, Bool) = dlsym(x->lib, "XSync");
    if (!get_visual || !create_colormap || !create_window || !free_info ||
        !intern_atom || !wm_protocols || !name || !map || !sync) return false;

    int count = 0;
    int screen = DefaultScreen(x->display);
    XVisualInfo match = { .visualid = visual ? (VisualID)visual : DefaultVisual(x->display, screen)->visualid,
                          .screen = screen };
    XVisualInfo *info = get_visual(x->display, VisualIDMask | VisualScreenMask, &match, &count);
    if (!info || count < 1) return false;
    Window root = RootWindow(x->display, screen);
    XSetWindowAttributes attrs = {
        .colormap = create_colormap(x->display, root, info->visual, AllocNone),
        .background_pixel = 0,
        .border_pixel = 0,
        .event_mask = StructureNotifyMask,
    };
    x->window = create_window(x->display, root, 0, 0, width, height, 0, info->depth, InputOutput,
                              info->visual, CWColormap | CWBackPixel | CWBorderPixel | CWEventMask, &attrs);
    free_info(info);
    if (!x->window) return false;
    x->wm_delete = intern_atom(x->display, "WM_DELETE_WINDOW", False);
    wm_protocols(x->display, x->window, &x->wm_delete, 1);
    name(x->display, x->window, "OpenATM Retro");
    map(x->display, x->window);
    sync(x->display, False);
    return true;
}

static bool retro_x11_poll(struct retro_x11 *x, unsigned *width, unsigned *height)
{
    if (!x->display) return true;
    while (x->pending(x->display)) {
        XEvent event;
        x->next_event(x->display, &event);
        if (event.type == DestroyNotify ||
            (event.type == ClientMessage && (Atom)event.xclient.data.l[0] == x->wm_delete)) return false;
        if (event.type == ConfigureNotify) {
            *width = (unsigned)event.xconfigure.width;
            *height = (unsigned)event.xconfigure.height;
        }
    }
    return true;
}

static void retro_x11_close(struct retro_x11 *x)
{
    if (x->display) x->close(x->display);
    if (x->lib) dlclose(x->lib);
}

#endif
