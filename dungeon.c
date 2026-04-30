// dungeon - autohide top-edge drag-and-drop source.
//
// Renders a vertical list of files at the top-center of the screen. The
// list hides itself with only a 2px sliver visible; moving the pointer
// to the top edge reveals it. Drag a row out to drop the file elsewhere.
// Source-only.
//
// Configurable via ~/.config/dungeon/config (key = value, # for comments).
// Recognised keys: background, text, highlight, font, width, row_height,
// peek_height, hide_delay_ms.
#define _POSIX_C_SOURCE 200809L
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define MAX_FILES 1024
#define TARGET_TYPE_URI 1

struct entry {
    char *uri;
    char *label;
    char *path;
};

struct config {
    char *bg;
    char *fg;
    char *hl;
    char *font;
    int width;
    int row_height;
    int peek_height;
    int hide_delay_ms;
};

static struct entry entries[MAX_FILES];
static int entry_count = 0;

static struct config cfg = {
    .bg = NULL, .fg = NULL, .hl = NULL, .font = NULL,
    .width = 380, .row_height = 22,
    .peek_height = 2, .hide_delay_ms = 250,
};

static GtkWidget *window;
static GtkWidget *bar;

static int mon_x = 0, mon_y = 0, mon_w = 0;
static int bar_x = 0;
static int bar_h = 0;
static int shown = 0;
static int dragging = 0;
static guint hide_timer = 0;
static int keep_open = 0;
static int verbose = 0;

// ------------------------------------------------------------------
// Config
// ------------------------------------------------------------------
static char *strip(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    *end = 0;
    return s;
}

static void set_str(char **dst, const char *src) {
    g_free(*dst);
    *dst = g_strdup(src);
}

static void load_defaults(void) {
    set_str(&cfg.bg,   "#292b2c");
    set_str(&cfg.fg,   "#eeeeec");
    set_str(&cfg.hl,   "#0074a6");
    set_str(&cfg.font, "PragmataPro");
}

static void load_config(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *s = strip(line);
        if (!*s || *s == '#') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = strip(s);
        char *v = strip(eq + 1);
        if      (!strcmp(k, "background"))    set_str(&cfg.bg, v);
        else if (!strcmp(k, "text"))          set_str(&cfg.fg, v);
        else if (!strcmp(k, "highlight"))     set_str(&cfg.hl, v);
        else if (!strcmp(k, "font"))          set_str(&cfg.font, v);
        else if (!strcmp(k, "width"))         cfg.width = atoi(v);
        else if (!strcmp(k, "row_height"))    cfg.row_height = atoi(v);
        else if (!strcmp(k, "peek_height"))   cfg.peek_height = atoi(v);
        else if (!strcmp(k, "hide_delay_ms")) cfg.hide_delay_ms = atoi(v);
    }
    fclose(f);
}

static void load_user_config(void) {
    load_defaults();
    const char *xdg = g_getenv("XDG_CONFIG_HOME");
    char *path;
    if (xdg && *xdg)
        path = g_build_filename(xdg, "dungeon", "config", NULL);
    else
        path = g_build_filename(g_get_home_dir(), ".config", "dungeon",
                                "config", NULL);
    load_config(path);
    if (verbose) fprintf(stderr, "config: %s\n", path);
    g_free(path);
}

// ------------------------------------------------------------------
// CSS
// ------------------------------------------------------------------
static void apply_css(void) {
    GtkCssProvider *prov = gtk_css_provider_new();
    char *css = g_strdup_printf(
        "window, .row {"
        "  background-color: %s;"
        "  color: %s;"
        "  font-family: \"%s\";"
        "  border-radius: 0;"
        "}"
        "button.row {"
        "  background-color: %s;"
        "  background-image: none;"
        "  color: %s;"
        "  border: none;"
        "  border-radius: 0;"
        "  box-shadow: none;"
        "  padding: 0 8px;"
        "  margin: 0;"
        "  min-height: 0;"
        "  font-family: \"%s\";"
        "}"
        "label {"
        "  color: inherit;"
        "  font-family: \"%s\";"
        "}"
        ".peek {"
        "  background-color: %s;"
        "  min-height: %dpx;"
        "}",
        cfg.bg, cfg.fg, cfg.font,
        cfg.bg, cfg.fg, cfg.font,
        cfg.font,
        cfg.hl, cfg.peek_height);
    gtk_css_provider_load_from_data(prov, css, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(prov),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_free(css);
    g_object_unref(prov);
}

// ------------------------------------------------------------------
// Show/hide
// ------------------------------------------------------------------
static void position_window(int show) {
    int y = show ? mon_y : (mon_y - bar_h + cfg.peek_height);
    gtk_window_move(GTK_WINDOW(window), bar_x, y);
}

static void show_bar(void) {
    if (shown) return;
    shown = 1;
    position_window(1);
}

static void hide_bar(void) {
    if (!shown || dragging) return;
    shown = 0;
    position_window(0);
}

static gboolean hide_timer_cb(gpointer d) {
    hide_timer = 0;
    hide_bar();
    return G_SOURCE_REMOVE;
}

static void cancel_hide(void) {
    if (hide_timer) { g_source_remove(hide_timer); hide_timer = 0; }
}

static void schedule_hide(void) {
    cancel_hide();
    hide_timer = g_timeout_add(cfg.hide_delay_ms, hide_timer_cb, NULL);
}

static gboolean on_enter(GtkWidget *w, GdkEventCrossing *e, gpointer d) {
    if (e->detail == GDK_NOTIFY_INFERIOR) return FALSE;
    cancel_hide();
    show_bar();
    return FALSE;
}

static gboolean on_leave(GtkWidget *w, GdkEventCrossing *e, gpointer d) {
    if (e->detail == GDK_NOTIFY_INFERIOR) return FALSE;
    schedule_hide();
    return FALSE;
}

static gboolean on_button_press(GtkWidget *w, GdkEventButton *e, gpointer d) {
    if (e->button == 2) { gtk_main_quit(); return TRUE; }
    return FALSE;
}

// ------------------------------------------------------------------
// Drag source
// ------------------------------------------------------------------
static void on_drag_begin(GtkWidget *w, GdkDragContext *ctx, gpointer d) {
    dragging = 1;
    cancel_hide();
}

static void on_drag_data_get(GtkWidget *w, GdkDragContext *ctx,
                             GtkSelectionData *data, guint info, guint time,
                             gpointer userdata) {
    char *uris[MAX_FILES + 1];
    for (int i = 0; i < entry_count; i++) uris[i] = entries[i].uri;
    uris[entry_count] = NULL;
    if (verbose) fprintf(stderr, "send: %d uris\n", entry_count);
    gtk_selection_data_set_uris(data, uris);
    g_signal_stop_emission_by_name(w, "drag-data-get");
}

static void on_drag_end(GtkWidget *w, GdkDragContext *ctx, gpointer d) {
    dragging = 0;
    if (!keep_open) { gtk_main_quit(); return; }
    schedule_hide();
}

// ------------------------------------------------------------------
// Rows
// ------------------------------------------------------------------
static GtkWidget *make_row(struct entry *e) {
    GtkWidget *btn = gtk_button_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "row");
    gtk_widget_set_size_request(btn, -1, cfg.row_height);

    GtkWidget *lbl = gtk_label_new(e->label);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_container_add(GTK_CONTAINER(btn), lbl);

    GtkTargetList *tl = gtk_target_list_new(NULL, 0);
    gtk_target_list_add_uri_targets(tl, TARGET_TYPE_URI);
    gtk_drag_source_set(btn, GDK_BUTTON1_MASK, NULL, 0,
                        GDK_ACTION_COPY | GDK_ACTION_LINK | GDK_ACTION_ASK);
    gtk_drag_source_set_target_list(btn, tl);
    g_signal_connect(btn, "drag-begin",     G_CALLBACK(on_drag_begin),    e);
    g_signal_connect(btn, "drag-data-get",  G_CALLBACK(on_drag_data_get), e);
    g_signal_connect(btn, "drag-end",       G_CALLBACK(on_drag_end),      e);
    g_signal_connect(btn, "button-press-event", G_CALLBACK(on_button_press), NULL);

    return btn;
}

// ------------------------------------------------------------------
// Args
// ------------------------------------------------------------------
static void add_arg(const char *arg) {
    if (entry_count >= MAX_FILES) {
        fprintf(stderr, "dungeon: max %d entries\n", MAX_FILES);
        return;
    }
    struct entry *e = &entries[entry_count];
    const char *colon = strstr(arg, "://");
    if (colon && colon != arg) {
        e->uri = g_strdup(arg);
        e->path = NULL;
        e->label = g_strdup(arg);
    } else {
        GFile *gf = g_file_new_for_commandline_arg(arg);
        e->uri = g_file_get_uri(gf);
        e->path = g_file_get_path(gf);
        e->label = e->path ? g_path_get_basename(e->path) : g_strdup(arg);
        g_object_unref(gf);
    }
    entry_count++;
}

// ------------------------------------------------------------------
// Geometry
// ------------------------------------------------------------------
static void compute_geometry(void) {
    GdkDisplay *display = gdk_display_get_default();
    GdkSeat *seat = gdk_display_get_default_seat(display);
    GdkDevice *pointer = gdk_seat_get_pointer(seat);

    int px = 0, py = 0;
    gdk_device_get_position(pointer, NULL, &px, &py);
    GdkMonitor *mon = gdk_display_get_monitor_at_point(display, px, py);
    if (!mon) mon = gdk_display_get_primary_monitor(display);
    if (!mon) mon = gdk_display_get_monitor(display, 0);

    GdkRectangle rect;
    gdk_monitor_get_geometry(mon, &rect);
    mon_x = rect.x;
    mon_y = rect.y;
    mon_w = rect.width;

    bar_h = entry_count * cfg.row_height + cfg.peek_height;
    bar_x = mon_x + (mon_w - cfg.width) / 2;
}

// ------------------------------------------------------------------
// X11 hints
// ------------------------------------------------------------------
static void apply_x11_hints(GtkWidget *w) {
    GdkWindow *gw = gtk_widget_get_window(w);
    if (!gw) return;
    Display *dpy = GDK_WINDOW_XDISPLAY(gw);
    Window xw = GDK_WINDOW_XID(gw);

    Atom wm_state = XInternAtom(dpy, "_NET_WM_STATE", False);
    Atom above    = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
    Atom sticky   = XInternAtom(dpy, "_NET_WM_STATE_STICKY", False);
    Atom skip_tb  = XInternAtom(dpy, "_NET_WM_STATE_SKIP_TASKBAR", False);
    Atom skip_pg  = XInternAtom(dpy, "_NET_WM_STATE_SKIP_PAGER", False);
    Atom states[] = { above, sticky, skip_tb, skip_pg };
    XChangeProperty(dpy, xw, wm_state, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)states, 4);
    XFlush(dpy);
}

static gboolean on_map(GtkWidget *w, GdkEvent *e, gpointer d) {
    apply_x11_hints(w);
    return FALSE;
}

static gboolean keep_raised(gpointer d) {
    GdkWindow *gw = gtk_widget_get_window(window);
    if (gw) {
        Display *dpy = GDK_WINDOW_XDISPLAY(gw);
        XRaiseWindow(dpy, GDK_WINDOW_XID(gw));
        XFlush(dpy);
    }
    return G_SOURCE_CONTINUE;
}

// ------------------------------------------------------------------
// main
// ------------------------------------------------------------------
static void usage(const char *p) {
    printf("Usage: %s [OPTIONS] FILE...\n", p);
    printf("  -I, --stdin     read filenames from stdin\n");
    printf("  -k, --keep      stay open after a drop (default: exit)\n");
    printf("  -v, --verbose   verbose\n");
    printf("  -h, --help      show help\n");
    printf("\n");
    printf("Config: ~/.config/dungeon/config\n");
    printf("Keys: background, text, highlight, font,\n");
    printf("      width, row_height, peek_height, hide_delay_ms\n");
}

int main(int argc, char **argv) {
    gtk_init(&argc, &argv);
    int read_stdin = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-I") || !strcmp(argv[i], "--stdin")) read_stdin = 1;
        else if (!strcmp(argv[i], "-k") || !strcmp(argv[i], "--keep")) keep_open = 1;
        else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) verbose = 1;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(argv[0]); return 0;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "dungeon: unknown option %s\n", argv[i]);
            return 1;
        } else {
            add_arg(argv[i]);
        }
    }
    if (read_stdin) {
        char buf[4096];
        while (fgets(buf, sizeof buf, stdin)) {
            char *nl = strchr(buf, '\n'); if (nl) *nl = 0;
            if (buf[0]) add_arg(buf);
        }
    }
    if (!entry_count) { usage(argv[0]); return 1; }

    load_user_config();
    apply_css();

    compute_geometry();

    window = gtk_window_new(GTK_WINDOW_POPUP);
    gtk_window_set_title(GTK_WINDOW(window), "dungeon");
    gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
    gtk_window_set_keep_above(GTK_WINDOW(window), TRUE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(window), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(window), TRUE);
    gtk_window_stick(GTK_WINDOW(window));
    gtk_window_set_default_size(GTK_WINDOW(window), cfg.width, bar_h);
    gtk_widget_set_size_request(window, cfg.width, bar_h);

    g_signal_connect(window, "destroy",       G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(window, "map-event",     G_CALLBACK(on_map), NULL);
    g_signal_connect(window, "enter-notify-event", G_CALLBACK(on_enter), NULL);
    g_signal_connect(window, "leave-notify-event", G_CALLBACK(on_leave), NULL);
    g_signal_connect(window, "button-press-event", G_CALLBACK(on_button_press), NULL);

    gtk_widget_add_events(window,
        GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK | GDK_BUTTON_PRESS_MASK);

    bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window), bar);

    for (int i = 0; i < entry_count; i++)
        gtk_box_pack_start(GTK_BOX(bar), make_row(&entries[i]), FALSE, FALSE, 0);

    // Thin highlight strip at the bottom — this is the sliver that
    // remains on screen when the bar is hidden (window slides upward).
    GtkWidget *peek = gtk_event_box_new();
    gtk_widget_set_size_request(peek, -1, cfg.peek_height);
    gtk_style_context_add_class(gtk_widget_get_style_context(peek), "peek");
    gtk_box_pack_end(GTK_BOX(bar), peek, FALSE, FALSE, 0);

    gtk_widget_show_all(window);

    // Use the actual rendered height for positioning so CSS padding,
    // borders or font metrics can't desync the peek geometry.
    GtkRequisition req;
    gtk_widget_get_preferred_size(window, NULL, &req);
    if (req.height > 0) bar_h = req.height;

    position_window(0);  // start hidden (peek)

    g_timeout_add(500, keep_raised, NULL);

    gtk_main();
    return 0;
}
