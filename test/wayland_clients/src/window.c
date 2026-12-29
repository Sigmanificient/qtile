/* window.c
 *
 * A plain window, for the tests that just need one: the Wayland counterpart of
 * test/scripts/xwindow.py. It takes the same arguments as window.py, which it
 * stands in for:
 *
 *     window --name <app id> <title> normal
 *
 * A GTK client takes ~400 ms to get its first window onto a compositor that has
 * just started, and here every test starts one.
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "client-base.h"
#include "xdg-shell-client-protocol.h"

#define DEFAULT_SIZE 100
#define COLOUR 0xFFFFFFFF

struct window {
    struct client_state base;

    struct xdg_wm_base *wm_base;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    struct buffer *buffer;

    int32_t width, height; // last configured size
    int32_t buffer_width, buffer_height;
    bool closed;
};

static void toplevel_configure(void *data, struct xdg_toplevel *toplevel, int32_t width,
                               int32_t height, struct wl_array *states) {
    (void)toplevel;
    (void)states;
    struct window *window = data;
    // 0 means that the size is up to us
    window->width = width > 0 ? width : DEFAULT_SIZE;
    window->height = height > 0 ? height : DEFAULT_SIZE;
}

static void toplevel_close(void *data, struct xdg_toplevel *toplevel) {
    (void)toplevel;
    struct window *window = data;
    window->closed = true;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
};

static void surface_configure(void *data, struct xdg_surface *xdg_surface, uint32_t serial) {
    struct window *window = data;
    struct buffer *old = NULL;

    xdg_surface_ack_configure(xdg_surface, serial);
    if (window->width != window->buffer_width || window->height != window->buffer_height) {
        old = window->buffer;
        window->buffer = create_buffer(&window->base, window->width, window->height, COLOUR);
        if (window->buffer == NULL) {
            fprintf(stderr, "window: failed to create a buffer\n");
            exit(1);
        }
        window->buffer_width = window->width;
        window->buffer_height = window->height;
        wl_surface_attach(window->surface, window->buffer->wl_buffer, 0, 0);
        wl_surface_damage_buffer(window->surface, 0, 0, INT32_MAX, INT32_MAX);
    }
    wl_surface_commit(window->surface);
    destroy_buffer(old);
}

static const struct xdg_surface_listener surface_listener = {
    .configure = surface_configure,
};

static void wm_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
    .ping = wm_ping,
};

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
                            const char *interface, uint32_t version) {
    struct window *window = data;

    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        window->base.compositor =
            wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        window->base.shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        window->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(window->wm_base, &wm_base_listener, window);
    }
}

static void registry_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static void signal_ready(void) {
    const char *path = getenv("QTILE_TEST_READY_FIFO");
    if (path == NULL) {
        return;
    }
    int fd = open(path, O_WRONLY);
    if (fd < 0 || write(fd, "ready\n", 6) != 6) {
        perror("window: ready fifo");
        exit(1);
    }
    close(fd);
}

int main(int argc, char **argv) {
    if (argc != 5 || strcmp(argv[1], "--name") != 0 || strcmp(argv[4], "normal") != 0) {
        fprintf(stderr, "usage: %s --name <app id> <title> normal\n", argv[0]);
        return 2;
    }

    struct window window = {0};
    struct client_state *base = &window.base;

    base->display = wl_display_connect(NULL);
    if (base->display == NULL) {
        perror("window: failed to connect to the display");
        return 1;
    }
    base->registry = wl_display_get_registry(base->display);
    wl_registry_add_listener(base->registry, &registry_listener, &window);
    wl_display_roundtrip(base->display);

    window.surface = wl_compositor_create_surface(base->compositor);
    window.xdg_surface = xdg_wm_base_get_xdg_surface(window.wm_base, window.surface);
    xdg_surface_add_listener(window.xdg_surface, &surface_listener, &window);
    window.toplevel = xdg_surface_get_toplevel(window.xdg_surface);
    xdg_toplevel_add_listener(window.toplevel, &toplevel_listener, &window);
    xdg_toplevel_set_app_id(window.toplevel, argv[2]);
    xdg_toplevel_set_title(window.toplevel, argv[3]);
    wl_surface_commit(window.surface);

    // The compositor answers with a configure event, and manages the window
    // once we have attached a buffer in response.
    while (window.buffer == NULL) {
        if (wl_display_dispatch(base->display) < 0) {
            return 1;
        }
    }
    wl_display_roundtrip(base->display);
    signal_ready();

    while (!window.closed) {
        if (wl_display_dispatch(base->display) < 0) {
            return 1;
        }
    }

    // Round-trip before exiting: tests take our exit to mean that qtile has
    // been told that the window is gone.
    xdg_toplevel_destroy(window.toplevel);
    xdg_surface_destroy(window.xdg_surface);
    wl_surface_destroy(window.surface);
    destroy_buffer(window.buffer);
    wl_display_roundtrip(base->display);
    xdg_wm_base_destroy(window.wm_base);
    wl_shm_destroy(base->shm);
    wl_compositor_destroy(base->compositor);
    wl_registry_destroy(base->registry);
    wl_display_disconnect(base->display);
    return 0;
}
