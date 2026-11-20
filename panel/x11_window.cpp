#include "x11_window.h"

#include <EGL/eglext.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <dlfcn.h>
#include <sys/select.h>

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstring>
#include <clocale>
#include <cstdio>
#include <vector>

#include "imgui.h"

#ifndef EGL_PLATFORM_X11_KHR
#define EGL_PLATFORM_X11_KHR 0x31D5
#endif

namespace {

ImGuiKey to_imgui_key(KeySym k) {
  switch (k) {
    case XK_Tab: return ImGuiKey_Tab;
    case XK_Left: return ImGuiKey_LeftArrow;
    case XK_Right: return ImGuiKey_RightArrow;
    case XK_Up: return ImGuiKey_UpArrow;
    case XK_Down: return ImGuiKey_DownArrow;
    case XK_Prior: return ImGuiKey_PageUp;
    case XK_Next: return ImGuiKey_PageDown;
    case XK_Home: return ImGuiKey_Home;
    case XK_End: return ImGuiKey_End;
    case XK_Insert: return ImGuiKey_Insert;
    case XK_Delete: return ImGuiKey_Delete;
    case XK_BackSpace: return ImGuiKey_Backspace;
    case XK_space: return ImGuiKey_Space;
    case XK_Return: return ImGuiKey_Enter;
    case XK_KP_Enter: return ImGuiKey_KeypadEnter;
    case XK_Escape: return ImGuiKey_Escape;
    case XK_a: case XK_A: return ImGuiKey_A;
    case XK_c: case XK_C: return ImGuiKey_C;
    case XK_v: case XK_V: return ImGuiKey_V;
    case XK_x: case XK_X: return ImGuiKey_X;
    case XK_y: case XK_Y: return ImGuiKey_Y;
    case XK_z: case XK_Z: return ImGuiKey_Z;
    default: return ImGuiKey_None;
  }
}

// 64x64 window icon matching icon.png (three sliders), as _NET_WM_ICON ARGB data.
void set_icon(Display* dpy, Window win) {
  const int n = 64;
  std::vector<unsigned long> data(2 + n * n, 0xff17191eUL);
  data[0] = n;
  data[1] = n;
  const unsigned long colours[3] = {0xff5dcaa5UL, 0xff85b7ebUL, 0xffef9f27UL};
  const int rows[3] = {17, 32, 47}, knobs[3] = {14, 36, 18};
  auto put = [&](int x, int y, unsigned long c) {
    if (x >= 0 && y >= 0 && x < n && y < n) data[2 + size_t(y) * n + x] = c;
  };
  for (int i = 0; i < 3; ++i) {
    for (int x = 12; x <= 52; ++x)
      for (int dy = -2; dy <= 2; ++dy) put(x, rows[i] + dy, colours[i]);
    for (int dy = -5; dy <= 5; ++dy)
      for (int dx = -5; dx <= 5; ++dx)
        if (dx * dx + dy * dy <= 25) put(knobs[i] + dx, rows[i] + dy, 0xffffffffUL);
  }
  const Atom icon = XInternAtom(dpy, "_NET_WM_ICON", False);
  XChangeProperty(dpy, win, icon, XA_CARDINAL, 32, PropModeReplace, reinterpret_cast<unsigned char*>(data.data()),
                  int(data.size()));
}

// Minimal runtime bindings (dlopen) for libpng's simplified API and Xcursor,
// so the build needs neither library.
struct PngImage {  // png_image
  void* opaque;
  uint32_t version, width, height, format, flags, colormap_entries, warning_or_error;
  char message[64];
};
struct XcursorImg {  // XcursorImage
  unsigned version, size, width, height, xhot, yhot, delay;
  unsigned* pixels;
};

// SteamVR's own laser pointer image, premultiplied ARGB for Xcursor.
bool load_steamvr_pointer(std::vector<unsigned>& argb, unsigned* w, unsigned* h) {
  void* png = dlopen("libpng16.so.16", RTLD_NOW | RTLD_LOCAL);
  if (!png) return false;
  auto begin = reinterpret_cast<int (*)(PngImage*, const char*)>(dlsym(png, "png_image_begin_read_from_file"));
  auto finish = reinterpret_cast<int (*)(PngImage*, const void*, void*, int32_t, void*)>(
      dlsym(png, "png_image_finish_read"));
  auto release = reinterpret_cast<void (*)(PngImage*)>(dlsym(png, "png_image_free"));
  bool ok = false;
  PngImage img{};
  img.version = 1;  // PNG_IMAGE_VERSION
  if (begin && finish && release && begin(&img, "/opt/steamvr/resources/overlay_pointer_circle.png") && img.width <= 256 &&
      img.height <= 256) {
    img.format = 0x13;  // PNG_FORMAT_BGRA: bytes B,G,R,A = little-endian ARGB
    argb.assign(size_t(img.width) * img.height, 0);
    if (finish(&img, nullptr, argb.data(), 0, nullptr)) {
      for (unsigned& p : argb) {  // Xcursor wants premultiplied alpha
        const unsigned a = p >> 24;
        const unsigned r = ((p >> 16 & 255) * a + 127) / 255, g = ((p >> 8 & 255) * a + 127) / 255,
                       b = ((p & 255) * a + 127) / 255;
        p = a << 24 | r << 16 | g << 8 | b;
      }
      *w = img.width;
      *h = img.height;
      ok = true;
    }
  }
  if (img.opaque && release) release(&img);
  dlclose(png);
  return ok;
}

// Under gamescope (the Steam Frame panels) the window's X cursor becomes the
// SteamVR overlay cursor, and an empty cursor hides the laser dot entirely, so
// the window uses SteamVR's own pointer image. On a desktop: the standard arrow.
bool set_steamvr_cursor(Display* dpy, Window win) {
  std::vector<unsigned> img_px;
  unsigned iw = 0, ih = 0;
  if (!load_steamvr_pointer(img_px, &iw, &ih)) return false;
  // SteamVR draws its pointer 0.0225 m wide (x cursorScale, default 1); gamescope
  // shows the X cursor 0.03 m wide. Pad the image so the dot comes out the same size.
  constexpr float kSteamVRPointerM = 0.0225f, kGamescopeCursorM = 0.03f;
  const unsigned w = unsigned(float(iw) * kGamescopeCursorM / kSteamVRPointerM + 0.5f);
  const unsigned h = unsigned(float(ih) * kGamescopeCursorM / kSteamVRPointerM + 0.5f);
  std::vector<unsigned> argb(size_t(w) * h, 0);
  for (unsigned y = 0; y < ih; ++y)
    std::copy_n(&img_px[size_t(y) * iw], iw, &argb[size_t(y + (h - ih) / 2) * w + (w - iw) / 2]);
  void* xc = dlopen("libXcursor.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!xc) return false;
  auto create = reinterpret_cast<XcursorImg* (*)(int, int)>(dlsym(xc, "XcursorImageCreate"));
  auto load = reinterpret_cast<Cursor (*)(Display*, const XcursorImg*)>(dlsym(xc, "XcursorImageLoadCursor"));
  auto destroy = reinterpret_cast<void (*)(XcursorImg*)>(dlsym(xc, "XcursorImageDestroy"));
  bool ok = false;
  if (create && load && destroy) {
    if (XcursorImg* img = create(int(w), int(h))) {
      img->xhot = w / 2;
      img->yhot = h / 2;
      std::copy(argb.begin(), argb.end(), img->pixels);
      if (Cursor c = load(dpy, img)) {
        XDefineCursor(dpy, win, c);
        XFreeCursor(dpy, c);
        ok = true;
      }
      destroy(img);
    }
  }
  // libXcursor stays loaded: Xlib may keep references into it for the display.
  return ok;
}

void set_cursor(Display* dpy, Window win) {
  if (XInternAtom(dpy, "GAMESCOPE_FOCUSED_APP", True) != None && set_steamvr_cursor(dpy, win)) {
    return;
  } else {
    Cursor c = XCreateFontCursor(dpy, XC_left_ptr);
    XDefineCursor(dpy, win, c);
    XFreeCursor(dpy, c);
  }
}

void send_modifiers(ImGuiIO& io, unsigned int state) {
  io.AddKeyEvent(ImGuiMod_Ctrl, (state & ControlMask) != 0);
  io.AddKeyEvent(ImGuiMod_Shift, (state & ShiftMask) != 0);
  io.AddKeyEvent(ImGuiMod_Alt, (state & Mod1Mask) != 0);
}

}  // namespace

bool X11Window::open(int width, int height, const char* title) {
  std::setlocale(LC_CTYPE, "");  // for UTF-8 text input
  Display* dpy = XOpenDisplay(nullptr);
  if (!dpy) {
    std::fprintf(stderr, "[framefx] cannot open the X display (is DISPLAY set?)\n");
    return false;
  }
  dpy_ = dpy;

  auto get_platform_display =
      reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
  if (get_platform_display) egl_dpy_ = get_platform_display(EGL_PLATFORM_X11_KHR, dpy, nullptr);
  if (egl_dpy_ == EGL_NO_DISPLAY) egl_dpy_ = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(dpy));
  if (egl_dpy_ == EGL_NO_DISPLAY || !eglInitialize(egl_dpy_, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_ES_API)) {
    std::fprintf(stderr, "[framefx] EGL init failed: 0x%x\n", eglGetError());
    return false;
  }
  const EGLint cfg_attr[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                             EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLConfig cfg = nullptr;
  EGLint n = 0;
  if (!eglChooseConfig(egl_dpy_, cfg_attr, &cfg, 1, &n) || n < 1) {
    std::fprintf(stderr, "[framefx] no suitable EGL config\n");
    return false;
  }

  // The X window must use the visual that matches the EGL config.
  EGLint visual_id = 0;
  eglGetConfigAttrib(egl_dpy_, cfg, EGL_NATIVE_VISUAL_ID, &visual_id);
  XVisualInfo tmpl{};
  tmpl.visualid = VisualID(visual_id);
  int nvis = 0;
  XVisualInfo* vi = XGetVisualInfo(dpy, VisualIDMask, &tmpl, &nvis);
  const Window root = DefaultRootWindow(dpy);
  XSetWindowAttributes swa{};
  swa.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask |
                   PointerMotionMask | StructureNotifyMask | FocusChangeMask | LeaveWindowMask | PropertyChangeMask;
  swa.background_pixel = 0;
  unsigned long mask = CWEventMask | CWBackPixel;
  Visual* visual = CopyFromParent;
  int depth = CopyFromParent;
  if (vi) {
    swa.colormap = XCreateColormap(dpy, root, vi->visual, AllocNone);
    swa.border_pixel = 0;
    mask |= CWColormap | CWBorderPixel;
    visual = vi->visual;
    depth = vi->depth;
  }
  win_ = XCreateWindow(dpy, root, 0, 0, unsigned(width), unsigned(height), 0, depth, InputOutput, visual, mask, &swa);
  if (vi) XFree(vi);

  XStoreName(dpy, win_, title);
  XClassHint hint{const_cast<char*>("framefx"), const_cast<char*>("FrameFX")};
  XSetClassHint(dpy, win_, &hint);
  Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
  XSetWMProtocols(dpy, win_, &wm_delete, 1);
  wm_delete_ = wm_delete;
  XSizeHints* size = XAllocSizeHints();
  size->flags = PMinSize;
  size->min_width = 900;
  size->min_height = 600;
  XSetWMNormalHints(dpy, win_, size);
  XFree(size);
  set_icon(dpy, win_);
  set_cursor(dpy, win_);
  XMapWindow(dpy, win_);
  // Close requests addressed to a window manager (_NET_CLOSE_WINDOW) go to the root window.
  XSelectInput(dpy, root, SubstructureNotifyMask);
  root_ = root;
  w_ = width;
  h_ = height;

  // Text input method, so typed (and on-screen keyboard) text arrives as UTF-8.
  XSetLocaleModifiers("");
  XIM im = XOpenIM(dpy, nullptr, nullptr, nullptr);
  if (!im) {
    XSetLocaleModifiers("@im=none");
    im = XOpenIM(dpy, nullptr, nullptr, nullptr);
  }
  if (im) {
    im_ = im;
    ic_ = XCreateIC(im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, win_, XNFocusWindow, win_,
                    nullptr);
  }

  egl_surf_ = eglCreateWindowSurface(egl_dpy_, cfg, static_cast<EGLNativeWindowType>(win_), nullptr);
  const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  egl_ctx_ = eglCreateContext(egl_dpy_, cfg, EGL_NO_CONTEXT, ctx_attr);
  if (egl_surf_ == EGL_NO_SURFACE || egl_ctx_ == EGL_NO_CONTEXT ||
      !eglMakeCurrent(egl_dpy_, egl_surf_, egl_surf_, egl_ctx_)) {
    std::fprintf(stderr, "[framefx] EGL surface/context failed: 0x%x\n", eglGetError());
    return false;
  }
  eglSwapInterval(egl_dpy_, 1);
  return true;
}

bool X11Window::pump(ImGuiIO& io, bool* had_input) {
  Display* dpy = static_cast<Display*>(dpy_);
  bool alive = true;
  while (XPending(dpy)) {
    XEvent e;
    XNextEvent(dpy, &e);
    if (XFilterEvent(&e, None)) continue;
    if (e.type == ClientMessage) {
      char* type = XGetAtomName(dpy, e.xclient.message_type);
      const bool ours = e.xclient.window == Window(win_);
      std::fprintf(stderr, "[framefx] x11: client message %s for window 0x%lx%s\n", type ? type : "?",
                   e.xclient.window, ours ? " (ours)" : "");
      if (ours && type && std::strcmp(type, "_NET_CLOSE_WINDOW") == 0) alive = false;
      if (ours && Atom(e.xclient.data.l[0]) == Atom(wm_delete_)) alive = false;
      if (type) XFree(type);
      continue;
    }
    if (e.xany.window != Window(win_)) continue;  // other windows' structure events from the root
    switch (e.type) {
      case UnmapNotify:
        std::fprintf(stderr, "[framefx] x11: window unmapped\n");
        break;
      case DestroyNotify:
        std::fprintf(stderr, "[framefx] x11: window destroyed\n");
        alive = false;
        break;
      case PropertyNotify: {
        char* name = XGetAtomName(dpy, e.xproperty.atom);
        long value = -1;  // first 32-bit item, e.g. the WM_STATE state (1 normal, 3 iconic, 0 withdrawn)
        Atom type = 0;
        int format = 0;
        unsigned long count = 0, after = 0;
        unsigned char* data = nullptr;
        if (e.xproperty.state != PropertyDelete &&
            XGetWindowProperty(dpy, win_, e.xproperty.atom, 0, 1, False, AnyPropertyType, &type, &format, &count,
                               &after, &data) == Success && data && format == 32 && count)
          value = *reinterpret_cast<long*>(data);
        if (data) XFree(data);
        std::fprintf(stderr, "[framefx] x11: property %s %s = %ld\n", name ? name : "?",
                     e.xproperty.state == PropertyDelete ? "deleted" : "changed", value);
        if (name) XFree(name);
        break;
      }
      case ConfigureNotify:
        if (e.xconfigure.width != w_ || e.xconfigure.height != h_) {
          w_ = e.xconfigure.width;
          h_ = e.xconfigure.height;
          *had_input = true;
        }
        break;
      case Expose:
        *had_input = true;
        break;
      case MotionNotify:
        io.AddMousePosEvent(float(e.xmotion.x), float(e.xmotion.y));
        *had_input = true;
        break;
      case LeaveNotify:
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        *had_input = true;
        break;
      case ButtonPress:
      case ButtonRelease: {
        const bool down = e.type == ButtonPress;
        const unsigned b = e.xbutton.button;
        io.AddMousePosEvent(float(e.xbutton.x), float(e.xbutton.y));
        if (b >= 1 && b <= 3) {
          io.AddMouseButtonEvent(b == 1 ? 0 : b == 3 ? 1 : 2, down);
        } else if (down) {
          // Wheel / stick: a slightly larger step than a desktop wheel feels right in VR.
          const float step = 1.5f;
          if (b == 4) io.AddMouseWheelEvent(0, step);
          if (b == 5) io.AddMouseWheelEvent(0, -step);
          if (b == 6) io.AddMouseWheelEvent(step, 0);
          if (b == 7) io.AddMouseWheelEvent(-step, 0);
        }
        *had_input = true;
        break;
      }
      case KeyPress:
      case KeyRelease: {
        const bool down = e.type == KeyPress;
        send_modifiers(io, e.xkey.state);
        KeySym sym = 0;
        char buf[64] = {};
        if (down) {
          Status status = 0;
          int len = ic_ ? Xutf8LookupString(static_cast<XIC>(ic_), &e.xkey, buf, sizeof(buf) - 1, &sym, &status)
                        : XLookupString(&e.xkey, buf, sizeof(buf) - 1, &sym, nullptr);
          if (len > 0 && static_cast<unsigned char>(buf[0]) >= 0x20 && buf[0] != 0x7f &&
              !(e.xkey.state & ControlMask)) {
            buf[len] = 0;
            io.AddInputCharactersUTF8(buf);
          }
        } else {
          sym = XLookupKeysym(&e.xkey, 0);
        }
        const ImGuiKey key = to_imgui_key(sym);
        if (key != ImGuiKey_None) io.AddKeyEvent(key, down);
        *had_input = true;
        break;
      }
      case FocusIn:
      case FocusOut:
        io.AddFocusEvent(e.type == FocusIn);
        if (ic_) (e.type == FocusIn ? XSetICFocus : XUnsetICFocus)(static_cast<XIC>(ic_));
        *had_input = true;
        break;
      default:
        break;
    }
  }
  return alive;
}

void X11Window::wait(int timeout_ms) {
  Display* dpy = static_cast<Display*>(dpy_);
  if (XPending(dpy)) return;
  const int fd = ConnectionNumber(dpy);
  fd_set fds;
  FD_ZERO(&fds);
  FD_SET(fd, &fds);
  timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
  select(fd + 1, &fds, nullptr, nullptr, &tv);
}

void X11Window::swap() { eglSwapBuffers(egl_dpy_, egl_surf_); }

unsigned long X11Window::steam_app_id() const {
  Display* dpy = static_cast<Display*>(dpy_);
  const Atom prop = XInternAtom(dpy, "STEAM_GAME", True);
  if (prop == None) return 0;
  Atom type = None;
  int format = 0;
  unsigned long count = 0, after = 0;
  unsigned char* data = nullptr;
  unsigned long id = 0;
  if (XGetWindowProperty(dpy, win_, prop, 0, 1, False, XA_CARDINAL, &type, &format, &count, &after, &data) ==
          Success &&
      data && count == 1 && format == 32)
    id = *reinterpret_cast<unsigned long*>(data);
  if (data) XFree(data);
  return id;
}

bool X11Window::raise(unsigned long window_id) {
  Display* dpy = XOpenDisplay(nullptr);
  if (!dpy) return false;
  XWindowAttributes attr{};
  // A stale id makes XGetWindowAttributes fail; ignore the X error it reports.
  XErrorHandler old = XSetErrorHandler([](Display*, XErrorEvent*) { return 0; });
  const bool alive = XGetWindowAttributes(dpy, Window(window_id), &attr) != 0;
  if (alive) {
    XEvent e{};
    e.xclient.type = ClientMessage;
    e.xclient.window = Window(window_id);
    e.xclient.message_type = XInternAtom(dpy, "_NET_ACTIVE_WINDOW", False);
    e.xclient.format = 32;
    e.xclient.data.l[0] = 1;  // request from a normal application
    XSendEvent(dpy, DefaultRootWindow(dpy), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
    XMapRaised(dpy, Window(window_id));
    XSync(dpy, False);
  }
  XSetErrorHandler(old);
  XCloseDisplay(dpy);
  return alive;
}

void X11Window::close() {
  if (egl_dpy_ != EGL_NO_DISPLAY) {
    eglMakeCurrent(egl_dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (egl_ctx_ != EGL_NO_CONTEXT) eglDestroyContext(egl_dpy_, egl_ctx_);
    if (egl_surf_ != EGL_NO_SURFACE) eglDestroySurface(egl_dpy_, egl_surf_);
    eglTerminate(egl_dpy_);
  }
  Display* dpy = static_cast<Display*>(dpy_);
  if (dpy) {
    if (ic_) XDestroyIC(static_cast<XIC>(ic_));
    if (im_) XCloseIM(static_cast<XIM>(im_));
    if (win_) XDestroyWindow(dpy, win_);
    XCloseDisplay(dpy);
  }
  dpy_ = nullptr;
  egl_dpy_ = EGL_NO_DISPLAY;
  egl_ctx_ = EGL_NO_CONTEXT;
  egl_surf_ = EGL_NO_SURFACE;
}
