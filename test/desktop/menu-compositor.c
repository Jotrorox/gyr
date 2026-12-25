/* KWin's appmenu v2 on a private headless Weston compositor. A real
 * wl_surface is required, and the probe reads the bus address delivered
 * by the client. No Plasma installation or generated headers required. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <libweston/libweston.h>
#include <wayland-server.h>

static const struct wl_interface *string_args[] = { NULL, NULL };
static const struct wl_message menu_ops[] = {
    { "set_address", "ss", string_args },
    { "release", "", NULL },
};
static const struct wl_interface menu = {
    "org_kde_kwin_appmenu", 2, 2, menu_ops, 0, NULL,
};
static const struct wl_interface *create_args[] = { &menu, &wl_surface_interface };
static const struct wl_message manager_ops[] = {
    { "create", "no", create_args },
    { "release", "2", NULL },
};
static const struct wl_interface manager = {
    "org_kde_kwin_appmenu_manager", 2, 2, manager_ops, 0, NULL,
};

static void record(struct wl_resource *item, const char *service, const char *path)
{
    FILE *stream = fopen(getenv("GYR_MENU_LOG"), "a");
    if (!stream) { perror("menu log"); exit(1); }
    uint32_t surface = (uint32_t)(uintptr_t)wl_resource_get_user_data(item);
    fprintf(stream, "%u %s %s\n", surface, service, path);
    if (fclose(stream)) { perror("menu log"); exit(1); }
}

static void set_address(struct wl_client *client, struct wl_resource *item,
                        const char *service, const char *path)
{
    (void)client;
    record(item, service, path);
}

static void release_menu(struct wl_client *client, struct wl_resource *item)
{
    (void)client;
    /* Distinguish an explicit release from a vanished connection. */
    record(item, "release", "-");
    wl_resource_destroy(item);
}

static const struct {
    void (*set_address)(struct wl_client *, struct wl_resource *, const char *, const char *);
    void (*release)(struct wl_client *, struct wl_resource *);
} menu_handlers = { set_address, release_menu };

static void create_menu(struct wl_client *client, struct wl_resource *owner,
                        uint32_t id, struct wl_resource *surface)
{
    struct wl_resource *item = wl_resource_create(client, &menu, wl_resource_get_version(owner), id);
    if (!item) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(item, &menu_handlers,
                                   (void *)(uintptr_t)wl_resource_get_id(surface), NULL);
}

static void release_manager(struct wl_client *client, struct wl_resource *owner)
{
    (void)client;
    wl_resource_destroy(owner);
}

static const struct {
    void (*create)(struct wl_client *, struct wl_resource *, uint32_t, struct wl_resource *);
    void (*release)(struct wl_client *, struct wl_resource *);
} manager_handlers = { create_menu, release_manager };

static void bind_manager(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    (void)data;
    struct wl_resource *owner = wl_resource_create(client, &manager, version, id);
    if (!owner) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(owner, &manager_handlers, NULL, NULL);
}

WL_EXPORT int wet_module_init(struct weston_compositor *compositor, int *argc, char *argv[])
{
    (void)argc;
    (void)argv;
    if (!getenv("GYR_MENU_LOG")) return -1;
    return wl_global_create(compositor->wl_display, &manager, 2, NULL, bind_manager) ? 0 : -1;
}
