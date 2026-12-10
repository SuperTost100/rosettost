/* ============================ Pieces still to come ============================
   Placeholders for the parts of the GUI glue that are not written yet, so the rest builds.
   Each is replaced by its own file. */

#ifndef RT_GUI_HAVE_CONTROLS
static void rt_comctl_register_classes(void); /* comctl.c */
static void rt_builtin_classes_init(void) { rt_comctl_register_classes(); }
static bool rt_ctl_string_msg(RtWnd *w, uint32_t msg) { (void)w; (void)msg; return false; }
static void rt_def_scroll_paint(RtWnd *w) { (void)w; }
static uint64_t rt_def_ctlcolor(uint32_t msg, uint64_t hdc) {
    (void)msg; (void)hdc;
    return rt_gui_sys_color_brush(msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX ? 5 : 15);
}
static uint64_t rt_def_nc_mouse(RtWnd *w, uint32_t msg, uint64_t wp, uint64_t lp) { (void)w; (void)msg; (void)wp; (void)lp; return 0; }
static void rt_child_frame_track(RtWnd *w, int how, int x0, int y0) { (void)w; (void)how; (void)x0; (void)y0; }
#endif

#ifndef RT_GUI_HAVE_MENUS
static void rt_menu_window_gone(uint64_t hwnd) { (void)hwnd; }
static uint64_t rt_menu_load_for_class(RtClass *k, uint64_t hinst) { (void)k; (void)hinst; return 0; }
static bool rt_sysmenu_item_enabled(uint64_t hwnd, uint32_t sc) { (void)hwnd; (void)sc; return true; }
#ifdef __APPLE__
static void rt_platform_set_menu(RtWnd *w) { (void)w; }
static void rt_platform_popup_menu(uint64_t hmenu, uint64_t hwnd, int x, int y, uint32_t flags, uint64_t *chosen) { (void)hmenu; (void)hwnd; (void)x; (void)y; (void)flags; *chosen = 0; }
static void rt_platform_menus_changed(uint64_t hwnd) { (void)hwnd; }
#endif
#endif

/* Icons drawn by the static and button controls. */
#ifdef RT_GUI_HAVE_RESOURCES
static bool rt_draw_icon_ex(uint64_t hdc, int x, int y, uint64_t hicon, int cx, int cy) {
    return rt_icon_draw(hdc, x, y, hicon, cx, cy, 0, RT_DI_MASK | RT_DI_IMAGE);
}
#else
static bool rt_draw_icon_ex(uint64_t hdc, int x, int y, uint64_t hicon, int cx, int cy) { (void)hdc; (void)x; (void)y; (void)hicon; (void)cx; (void)cy; return false; }
#endif
