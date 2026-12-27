// langcaret - shows the new keyboard language next to the text caret on Hyprland.
//
// It registers as a Wayland input method only so that it can place a popup at the caret: it never grabs the
// keyboard or commits text. Where no text field is active it falls back to a layer surface by the mouse pointer.
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <pango/pangocairo.h>
#include <wayland-client.h>

#include "input-method-unstable-v2-client-protocol.h"
#include "labels.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

// ---- look & feel: Shizuku palette (matches dotfiles/noctalia/Shizuku.json), edit and rebuild ----
#define FONT       "JetBrains Mono Bold 11"
#define BG         0x282727
#define FG         0xc5c9c5
#define ACCENT     0xe46876
#define WIDTH      42 // logical px
#define HEIGHT     28
#define RADIUS     8
#define GAP        6   // between the caret and the banner
#define SCALE      2   // render density; the viewport brings it back to logical size
#define SHOW_MS    900 // fully visible
#define FADE_MS    200
#define FADE_STEPS 8

struct output {
    struct wl_output      *wl;
    struct zxdg_output_v1 *xdg;
    int                    x, y, w, h;
    struct output         *next;
};

static struct wl_display                  *display;
static struct wl_compositor               *compositor;
static struct wl_shm                      *shm;
static struct wl_seat                     *seat;
static struct wp_viewporter               *viewporter;
static struct zwlr_layer_shell_v1         *layer_shell;
static struct zwp_input_method_manager_v2 *im_manager;
static struct zxdg_output_manager_v1      *xdg_outputs;
static struct output                      *outputs;

// The banner is either an input popup (at the caret) or a layer surface (at the pointer).
static struct wl_surface                  *surface;
static struct wp_viewport                 *viewport;
static struct zwp_input_popup_surface_v2  *popup;
static struct zwlr_layer_surface_v1       *layer;

static struct zwp_input_method_v2 *im;
static bool                        im_pending, im_active;
static char                        label[8];
static int64_t                     shown_at = -1; // -1: hidden

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// ---- drawing ----

static void set_color(cairo_t *cr, unsigned rgb, double alpha) {
    cairo_set_source_rgba(cr, (rgb >> 16 & 0xff) / 255.0, (rgb >> 8 & 0xff) / 255.0, (rgb & 0xff) / 255.0, alpha);
}

static void buffer_release(void *data, struct wl_buffer *buffer) {
    (void)data;
    wl_buffer_destroy(buffer);
}
static const struct wl_buffer_listener buffer_listener = {buffer_release};

static void draw(double alpha) {
    const int w = WIDTH * SCALE, h = HEIGHT * SCALE, stride = w * 4, size = stride * h;
    int       fd = memfd_create("langcaret", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, size) < 0) {
        perror("langcaret: buffer");
        exit(1);
    }
    void *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        perror("langcaret: mmap");
        exit(1);
    }

    cairo_surface_t *image = cairo_image_surface_create_for_data(pixels, CAIRO_FORMAT_ARGB32, w, h, stride);
    cairo_t         *cr    = cairo_create(image);
    cairo_scale(cr, SCALE, SCALE);

    const double r = RADIUS, x0 = 0.5, y0 = 0.5, x1 = WIDTH - 0.5, y1 = HEIGHT - 0.5;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x1 - r, y0 + r, r, -G_PI / 2, 0);
    cairo_arc(cr, x1 - r, y1 - r, r, 0, G_PI / 2);
    cairo_arc(cr, x0 + r, y1 - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, x0 + r, y0 + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
    set_color(cr, BG, alpha);
    cairo_fill_preserve(cr);
    set_color(cr, ACCENT, alpha);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    PangoLayout          *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *font   = pango_font_description_from_string(FONT);
    int                   tw, th;
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, label, -1);
    pango_layout_get_pixel_size(layout, &tw, &th);
    set_color(cr, FG, alpha);
    cairo_move_to(cr, (WIDTH - tw) / 2.0, (HEIGHT - th) / 2.0);
    pango_cairo_show_layout(cr, layout);

    pango_font_description_free(font);
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(image);
    munmap(pixels, size);

    struct wl_shm_pool *pool   = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer   *buffer = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_buffer_add_listener(buffer, &buffer_listener, NULL);
    wl_shm_pool_destroy(pool);
    close(fd);

    wp_viewport_set_destination(viewport, WIDTH, HEIGHT);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, w, h);
    wl_surface_commit(surface);
}

// ---- surfaces ----

static void hide(void) {
    if (popup)
        zwp_input_popup_surface_v2_destroy(popup);
    if (layer)
        zwlr_layer_surface_v1_destroy(layer);
    if (viewport)
        wp_viewport_destroy(viewport);
    if (surface)
        wl_surface_destroy(surface);
    popup    = NULL;
    layer    = NULL;
    viewport = NULL;
    surface  = NULL;
    shown_at = -1;
}

static void create_surface(void) {
    surface  = wl_compositor_create_surface(compositor);
    viewport = wp_viewporter_get_viewport(viewporter, surface);
    struct wl_region *none = wl_compositor_create_region(compositor); // clicks pass through
    wl_surface_set_input_region(surface, none);
    wl_region_destroy(none);
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
    (void)data, (void)w, (void)h;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    draw(1);
}
static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data, (void)ls;
    hide();
}
static const struct zwlr_layer_surface_v1_listener layer_listener = {layer_configure, layer_closed};

// Connects to one of Hyprland's sockets: ".socket.sock" (requests) or ".socket2.sock" (events).
static int hypr_connect(const char *name) {
    const char        *runtime = getenv("XDG_RUNTIME_DIR"), *signature = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (!runtime || !signature ||
        snprintf(addr.sun_path, sizeof addr.sun_path, "%s/hypr/%s/%s", runtime, signature, name) >= (int)sizeof addr.sun_path)
        return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

// Sends one request to Hyprland and reads the start of the reply.
static bool hypr_request(const char *request, char *reply, size_t size) {
    int fd = hypr_connect(".socket.sock");
    if (fd < 0)
        return false;
    ssize_t n = -1;
    if (write(fd, request, strlen(request)) == (ssize_t)strlen(request))
        n = read(fd, reply, size - 1);
    close(fd);
    reply[n > 0 ? n : 0] = '\0';
    return n > 0;
}

static bool window_focused(void) {
    char reply[64];
    return hypr_request("activewindow", reply, sizeof reply) && !strncmp(reply, "Window ", 7);
}

static void show_at_pointer(void) {
    int x, y;
    char reply[64];
    if (!hypr_request("cursorpos", reply, sizeof reply) || sscanf(reply, "%d, %d", &x, &y) != 2)
        return;
    struct output *o = outputs;
    while (o && !(x >= o->x && x < o->x + o->w && y >= o->y && y < o->y + o->h))
        o = o->next;
    if (!o)
        return;

    int left = x - o->x + GAP * 2, top = y - o->y + GAP * 2;
    if (left > o->w - WIDTH)
        left = o->w - WIDTH;
    if (top > o->h - HEIGHT)
        top = o->h - HEIGHT;

    create_surface();
    layer = zwlr_layer_shell_v1_get_layer_surface(layer_shell, surface, o->wl, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "langcaret");
    zwlr_layer_surface_v1_add_listener(layer, &layer_listener, NULL);
    zwlr_layer_surface_v1_set_size(layer, WIDTH, HEIGHT);
    zwlr_layer_surface_v1_set_anchor(layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    zwlr_layer_surface_v1_set_margin(layer, top, 0, 0, left);
    zwlr_layer_surface_v1_set_exclusive_zone(layer, -1); // ignore bars
    wl_surface_commit(surface); // drawn once configured
}

// Some apps (Chrome, until the caret first moves) report an empty rectangle instead of the caret's position.
// The popup would land in the window's corner, so use the pointer instead.
static void popup_rectangle(void *data, struct zwp_input_popup_surface_v2 *p, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)data, (void)p, (void)x, (void)y;
    if (w || h)
        return;
    int64_t since = shown_at;
    hide();
    shown_at = since;
    show_at_pointer();
}
static const struct zwp_input_popup_surface_v2_listener popup_listener = {popup_rectangle};

static void show(void) {
    hide();
    shown_at = now_ms();
    // Hyprland sends no deactivate when focus moves to an empty workspace, so check for a window too.
    if (im_active && window_focused()) {
        create_surface();
        popup = zwp_input_method_v2_get_input_popup_surface(im, surface);
        zwp_input_popup_surface_v2_add_listener(popup, &popup_listener, NULL);
        draw(1);
    } else {
        show_at_pointer();
    }
}

// ---- input method: only used to learn whether a text field is focused ----

static void im_activate(void *d, struct zwp_input_method_v2 *m) {
    (void)d, (void)m;
    im_pending = true;
}
static void im_deactivate(void *d, struct zwp_input_method_v2 *m) {
    (void)d, (void)m;
    im_pending = false;
}
static void im_surrounding(void *d, struct zwp_input_method_v2 *m, const char *t, uint32_t c, uint32_t a) {
    (void)d, (void)m, (void)t, (void)c, (void)a;
}
static void im_cause(void *d, struct zwp_input_method_v2 *m, uint32_t cause) {
    (void)d, (void)m, (void)cause;
}
static void im_content_type(void *d, struct zwp_input_method_v2 *m, uint32_t hint, uint32_t purpose) {
    (void)d, (void)m, (void)hint, (void)purpose;
}
static void im_done(void *d, struct zwp_input_method_v2 *m) {
    (void)d, (void)m;
    if (im_active && !im_pending && popup) // the text field lost focus: don't leave the banner behind
        hide();
    im_active = im_pending;
}
static void im_unavailable(void *d, struct zwp_input_method_v2 *m) {
    (void)d, (void)m;
    fputs("langcaret: another input method is already running (fcitx5, ibus, another langcaret?)\n", stderr);
    exit(1);
}
static const struct zwp_input_method_v2_listener im_listener = {
    im_activate, im_deactivate, im_surrounding, im_cause, im_content_type, im_done, im_unavailable,
};

// ---- globals ----

static void xdg_position(void *data, struct zxdg_output_v1 *x, int32_t px, int32_t py) {
    (void)x;
    struct output *o = data;
    o->x = px, o->y = py;
}
static void xdg_size(void *data, struct zxdg_output_v1 *x, int32_t w, int32_t h) {
    (void)x;
    struct output *o = data;
    o->w = w, o->h = h;
}
static void xdg_done(void *d, struct zxdg_output_v1 *x) {
    (void)d, (void)x;
}
static void xdg_string(void *d, struct zxdg_output_v1 *x, const char *s) {
    (void)d, (void)x, (void)s;
}
static const struct zxdg_output_v1_listener xdg_listener = {xdg_position, xdg_size, xdg_done, xdg_string, xdg_string};

static void watch_output(struct output *o) {
    if (!xdg_outputs || o->xdg)
        return;
    o->xdg = zxdg_output_manager_v1_get_xdg_output(xdg_outputs, o->wl);
    zxdg_output_v1_add_listener(o->xdg, &xdg_listener, o);
}

static void global_add(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
    (void)data, (void)version;
#define BIND(var, type, v)                             \
    if (!strcmp(iface, type##_interface.name))         \
    var = wl_registry_bind(reg, name, &type##_interface, v)
    BIND(compositor, wl_compositor, 4);
    BIND(shm, wl_shm, 1);
    BIND(seat, wl_seat, 1);
    BIND(viewporter, wp_viewporter, 1);
    BIND(layer_shell, zwlr_layer_shell_v1, 1);
    BIND(im_manager, zwp_input_method_manager_v2, 1);
    BIND(xdg_outputs, zxdg_output_manager_v1, 2);
#undef BIND
    if (!strcmp(iface, wl_output_interface.name)) {
        struct output *o = calloc(1, sizeof *o);
        o->wl            = wl_registry_bind(reg, name, &wl_output_interface, 1);
        o->next          = outputs;
        outputs          = o;
        watch_output(o); // monitor plugged in later
    }
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {
    (void)d, (void)r, (void)n; // an unplugged monitor keeps a stale entry; the pointer can't be on it
}
static const struct wl_registry_listener registry_listener = {global_add, global_remove};

// ---- main loop ----

// Advances the fade. Returns how long poll() may sleep, -1 for forever.
static int tick(void) {
    if (shown_at < 0)
        return -1;
    int64_t age = now_ms() - shown_at;
    if (age < SHOW_MS)
        return SHOW_MS - age;
    if (age >= SHOW_MS + FADE_MS) {
        hide();
        return -1;
    }
    draw(1.0 - (double)(age - SHOW_MS) / FADE_MS);
    return FADE_MS / FADE_STEPS;
}

int main(void) {
    display = wl_display_connect(NULL);
    if (!display) {
        fputs("langcaret: no Wayland display\n", stderr);
        return 1;
    }
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(display);
    if (!compositor || !shm || !seat || !viewporter || !layer_shell || !im_manager || !xdg_outputs) {
        fputs("langcaret: the compositor lacks a required protocol\n", stderr);
        return 1;
    }
    for (struct output *o = outputs; o; o = o->next)
        watch_output(o);
    im = zwp_input_method_manager_v2_get_input_method(im_manager, seat);
    zwp_input_method_v2_add_listener(im, &im_listener, NULL);
    wl_display_roundtrip(display);

    int events = hypr_connect(".socket2.sock");
    if (events < 0) {
        fputs("langcaret: cannot reach Hyprland's event socket\n", stderr);
        return 1;
    }

    char   line[1024], shown[sizeof label] = "";
    size_t used = 0;
    for (;;) {
        int timeout = tick();
        wl_display_flush(display);
        struct pollfd fds[] = {{wl_display_get_fd(display), POLLIN, 0}, {events, POLLIN, 0}};
        if (poll(fds, 2, timeout) < 0 && errno != EINTR)
            return 1;
        if (fds[0].revents && wl_display_dispatch(display) < 0)
            return 1;
        if (!fds[1].revents)
            continue;

        ssize_t n = read(events, line + used, sizeof line - used);
        if (n <= 0)
            return 0; // Hyprland exited
        used += n;
        char *start = line, *end;
        while ((end = memchr(start, '\n', line + used - start))) {
            *end = '\0';
            char next[sizeof label];
            // Switching all keyboards reports one event per keyboard: react to the first only.
            if (parse_layout_event(start, next, sizeof next) && strcmp(next, shown)) {
                strcpy(shown, next);
                strcpy(label, next);
                show();
            }
            start = end + 1;
        }
        used -= start - line;
        memmove(line, start, used);
        if (used == sizeof line) // overlong line (a window title): drop it
            used = 0;
    }
}
