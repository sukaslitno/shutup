#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <glib.h>
#include <limits.h>
#include <pulse/glib-mainloop.h>
#include <pulse/pulseaudio.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/*
 * Shutup for Linux — ultra-lightweight native microphone kill switch.
 * - Pure C + GLib/GDBus + libpulse (works on PipeWire via pipewire-pulse and PulseAudio)
 * - Event-driven, 0.0% idle CPU, zero polling, no GTK/Qt/Electron
 * - Tray icon via org.kde.StatusNotifierItem + com.canonical.dbusmenu
 *   Left-click: instant mute toggle | Right-click: minimal menu
 * - Global Ctrl+Shift+M on X11 via runtime dlopen(libX11.so.6)
 * - Instant `shutup --toggle` IPC over UNIX socket for Wayland compositor shortcuts
 */

typedef struct {
    const char *mute_mic;
    const char *unmute_mic;
    const char *launch_at_login;
    const char *quit;
    const char *title_muted;
    const char *title_live;
} Strings;

static const Strings *get_strings(void) {
    static const Strings kEn = {
        .mute_mic = "Mute Microphone",
        .unmute_mic = "Unmute Microphone",
        .launch_at_login = "Launch at Login",
        .quit = "Quit",
        .title_muted = "Shutup — Microphone muted",
        .title_live = "Shutup — Microphone live",
    };
    static const Strings kRu = {
        .mute_mic = "Выключить микрофон",
        .unmute_mic = "Включить микрофон",
        .launch_at_login = "Запускать при входе",
        .quit = "Выйти",
        .title_muted = "Shutup — Микрофон выключен",
        .title_live = "Shutup — Микрофон включён",
    };
    const char *lang = g_getenv("LC_MESSAGES");
    if (!lang || !*lang) lang = g_getenv("LANG");
    if (lang && g_str_has_prefix(lang, "ru")) return &kRu;
    return &kEn;
}

typedef struct {
    uint32_t index;
    char *name;
    bool muted;
} AudioSource;

/* Minimal X11 runtime bindings via dlopen so pure Wayland has zero hard X11 dependency */
typedef void X11Display;
typedef unsigned long X11Window;
typedef unsigned int X11KeyCode;
typedef unsigned long X11KeySym;

typedef struct {
    int type;
    unsigned long serial;
    int send_event;
    X11Display *display;
    X11Window window;
    X11Window root;
    X11Window subwindow;
    unsigned long time;
    int x, y, x_root, y_root;
    unsigned int state;
    unsigned int keycode;
    int same_screen;
} X11KeyEvent;

typedef union {
    int type;
    X11KeyEvent xkey;
    long pad[24];
} X11Event;

typedef struct {
    void *lib;
    X11Display *display;
    X11Window root;
    X11KeyCode keycode_m;
    int (*XConnectionNumber)(X11Display *);
    int (*XPending)(X11Display *);
    int (*XNextEvent)(X11Display *, X11Event *);
    int (*XCloseDisplay)(X11Display *);
    guint io_watch_id;
} X11HotKey;

typedef struct {
    GMainLoop *loop;
    pa_glib_mainloop *pa_ml;
    pa_context *pa_ctx;

    char *default_source_name;
    GArray *sources; /* Array of AudioSource */
    bool is_muted;
    bool initialized_state;
    gint64 last_self_apply_us;

    GDBusConnection *dbus;
    guint sni_reg_id;
    guint menu_reg_id;
    guint watcher_sub_id;
    guint32 menu_revision;

    int ipc_fd;
    guint ipc_watch_id;
    char socket_path[108];

    X11HotKey x11;
} App;

static App g_app = {0};

static void sni_emit_updated(void);
static void menu_emit_updated(void);
static void apply_mute_all(bool muted);

/* ---------------- Autostart (~/.config/autostart/shutup.desktop) ---------------- */

static char *autostart_file_path(void) {
    const char *cfg = g_get_user_config_dir();
    return g_build_filename(cfg, "autostart", "shutup.desktop", NULL);
}

static bool is_autostart_enabled(void) {
    char *path = autostart_file_path();
    bool exists = g_file_test(path, G_FILE_TEST_EXISTS);
    g_free(path);
    return exists;
}

static void set_autostart_enabled(bool enabled) {
    char *path = autostart_file_path();
    if (enabled) {
        char *dir = g_path_get_dirname(path);
        g_mkdir_with_parents(dir, 0755);
        g_free(dir);

        char exe[PATH_MAX] = {0};
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        const char *exec_cmd = (n > 0) ? exe : "shutup";

        char *content = g_strdup_printf(
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=Shutup\n"
            "Comment=Ultra-lightweight system microphone mute toggle\n"
            "Exec=%s\n"
            "Icon=audio-input-microphone-symbolic\n"
            "Terminal=false\n"
            "X-GNOME-Autostart-enabled=true\n",
            exec_cmd);
        g_file_set_contents(path, content, -1, NULL);
        g_free(content);
    } else {
        unlink(path);
    }
    g_free(path);
    menu_emit_updated();
}

/* ---------------- PulseAudio / PipeWire Event-Driven Core ---------------- */

static void clear_sources(void) {
    if (!g_app.sources) return;
    for (guint i = 0; i < g_app.sources->len; ++i) {
        AudioSource *src = &g_array_index(g_app.sources, AudioSource, i);
        g_free(src->name);
    }
    g_array_set_size(g_app.sources, 0);
}

static bool compute_system_muted(void) {
    if (!g_app.sources || g_app.sources->len == 0) return g_app.is_muted;
    if (g_app.default_source_name) {
        for (guint i = 0; i < g_app.sources->len; ++i) {
            AudioSource *src = &g_array_index(g_app.sources, AudioSource, i);
            if (g_strcmp0(src->name, g_app.default_source_name) == 0) {
                return src->muted;
            }
        }
    }
    for (guint i = 0; i < g_app.sources->len; ++i) {
        AudioSource *src = &g_array_index(g_app.sources, AudioSource, i);
        if (!src->muted) return false;
    }
    return true;
}

static void apply_mute_all(bool muted) {
    g_app.is_muted = muted;
    g_app.last_self_apply_us = g_get_monotonic_time();

    if (g_app.pa_ctx && pa_context_get_state(g_app.pa_ctx) == PA_CONTEXT_READY && g_app.sources) {
        for (guint i = 0; i < g_app.sources->len; ++i) {
            AudioSource *src = &g_array_index(g_app.sources, AudioSource, i);
            src->muted = muted;
            pa_operation *op = pa_context_set_source_mute_by_index(
                g_app.pa_ctx, src->index, muted ? 1 : 0, NULL, NULL);
            if (op) pa_operation_unref(op);
        }
    }
    sni_emit_updated();
    menu_emit_updated();
}

static void toggle_mute(void) {
    apply_mute_all(!g_app.is_muted);
}

static void on_source_list_cb(pa_context *c, const pa_source_info *info, int eol, void *userdata) {
    bool enforce_if_muted = (userdata != NULL);
    if (eol > 0) {
        if (!g_app.initialized_state) {
            g_app.is_muted = compute_system_muted();
            g_app.initialized_state = true;
            if (g_app.is_muted) {
                apply_mute_all(true);
            } else {
                sni_emit_updated();
                menu_emit_updated();
            }
            return;
        }

        if (enforce_if_muted && g_app.is_muted) {
            apply_mute_all(true);
            return;
        }

        gint64 elapsed_us = g_get_monotonic_time() - g_app.last_self_apply_us;
        if (elapsed_us >= 350000) {
            bool actual = compute_system_muted();
            if (actual != g_app.is_muted) {
                g_app.is_muted = actual;
                sni_emit_updated();
                menu_emit_updated();
            }
        }
        return;
    }
    if (eol < 0 || !info) return;

    /* Skip sink monitors (loopback outputs), keep real microphones only. */
    if (info->monitor_of_sink != PA_INVALID_INDEX) return;

    AudioSource entry = {
        .index = info->index,
        .name = g_strdup(info->name ? info->name : ""),
        .muted = info->mute != 0,
    };
    g_array_append_val(g_app.sources, entry);
    (void)c;
}

static void refresh_sources(bool enforce_if_muted) {
    if (!g_app.pa_ctx || pa_context_get_state(g_app.pa_ctx) != PA_CONTEXT_READY) return;
    clear_sources();
    pa_operation *op = pa_context_get_source_info_list(
        g_app.pa_ctx, on_source_list_cb, enforce_if_muted ? (void *)1 : NULL);
    if (op) pa_operation_unref(op);
}

static void on_server_info_cb(pa_context *c, const pa_server_info *info, void *userdata) {
    bool enforce_if_muted = (userdata != NULL);
    if (info && info->default_source_name) {
        g_free(g_app.default_source_name);
        g_app.default_source_name = g_strdup(info->default_source_name);
    }
    refresh_sources(enforce_if_muted);
    (void)c;
}

static void on_pa_subscribe_cb(
    pa_context *c,
    pa_subscription_event_type_t t,
    uint32_t idx,
    void *userdata) {
    (void)idx;
    (void)userdata;
    pa_subscription_event_type_t fac = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    pa_subscription_event_type_t op_type = t & PA_SUBSCRIPTION_EVENT_TYPE_MASK;

    if (fac == PA_SUBSCRIPTION_EVENT_SERVER) {
        pa_operation *op = pa_context_get_server_info(c, on_server_info_cb, (void *)1);
        if (op) pa_operation_unref(op);
    } else if (fac == PA_SUBSCRIPTION_EVENT_SOURCE) {
        bool enforce = (op_type == PA_SUBSCRIPTION_EVENT_NEW);
        refresh_sources(enforce);
    }
}

static void connect_pulse(void);

static gboolean reconnect_pulse_cb(gpointer data) {
    (void)data;
    connect_pulse();
    return G_SOURCE_REMOVE;
}

static void on_pa_state_cb(pa_context *c, void *userdata) {
    (void)userdata;
    switch (pa_context_get_state(c)) {
    case PA_CONTEXT_READY: {
        pa_context_set_subscribe_callback(c, on_pa_subscribe_cb, NULL);
        pa_operation *sub = pa_context_subscribe(
            c,
            (pa_subscription_mask_t)(PA_SUBSCRIPTION_MASK_SOURCE | PA_SUBSCRIPTION_MASK_SERVER),
            NULL,
            NULL);
        if (sub) pa_operation_unref(sub);
        pa_operation *srv = pa_context_get_server_info(c, on_server_info_cb, NULL);
        if (srv) pa_operation_unref(srv);
        break;
    }
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
        if (g_app.pa_ctx == c) {
            pa_context_unref(g_app.pa_ctx);
            g_app.pa_ctx = NULL;
            g_timeout_add_seconds(2, reconnect_pulse_cb, NULL);
        }
        break;
    default:
        break;
    }
}

static void connect_pulse(void) {
    if (g_app.pa_ctx) return;
    pa_mainloop_api *api = pa_glib_mainloop_get_api(g_app.pa_ml);
    g_app.pa_ctx = pa_context_new(api, "Shutup");
    if (!g_app.pa_ctx) return;
    pa_context_set_state_callback(g_app.pa_ctx, on_pa_state_cb, NULL);
    pa_context_connect(g_app.pa_ctx, NULL, PA_CONTEXT_NOFAIL, NULL);
}

/* ---------------- StatusNotifierItem + DBusMenu (Zero GTK!) ---------------- */

static const char *kSNI_XML =
    "<node>"
    "  <interface name='org.kde.StatusNotifierItem'>"
    "    <property name='Category' type='s' access='read'/>"
    "    <property name='Id' type='s' access='read'/>"
    "    <property name='Title' type='s' access='read'/>"
    "    <property name='Status' type='s' access='read'/>"
    "    <property name='IconName' type='s' access='read'/>"
    "    <property name='ItemIsMenu' type='b' access='read'/>"
    "    <property name='Menu' type='o' access='read'/>"
    "    <method name='Activate'>"
    "      <arg name='x' type='i' direction='in'/>"
    "      <arg name='y' type='i' direction='in'/>"
    "    </method>"
    "    <method name='SecondaryActivate'>"
    "      <arg name='x' type='i' direction='in'/>"
    "      <arg name='y' type='i' direction='in'/>"
    "    </method>"
    "    <signal name='NewIcon'/>"
    "    <signal name='NewTitle'/>"
    "    <signal name='NewStatus'><arg type='s'/></signal>"
    "  </interface>"
    "</node>";

static const char *kDBusMenu_XML =
    "<node>"
    "  <interface name='com.canonical.dbusmenu'>"
    "    <property name='Version' type='u' access='read'/>"
    "    <property name='Status' type='s' access='read'/>"
    "    <method name='GetLayout'>"
    "      <arg name='parentId' type='i' direction='in'/>"
    "      <arg name='recursionDepth' type='i' direction='in'/>"
    "      <arg name='propertyNames' type='as' direction='in'/>"
    "      <arg name='revision' type='u' direction='out'/>"
    "      <arg name='layout' type='(ia{sv}av)' direction='out'/>"
    "    </method>"
    "    <method name='Event'>"
    "      <arg name='id' type='i' direction='in'/>"
    "      <arg name='eventId' type='s' direction='in'/>"
    "      <arg name='data' type='v' direction='in'/>"
    "      <arg name='timestamp' type='u' direction='in'/>"
    "    </method>"
    "    <method name='AboutToShow'>"
    "      <arg name='id' type='i' direction='in'/>"
    "      <arg name='needUpdate' type='b' direction='out'/>"
    "    </method>"
    "    <signal name='LayoutUpdated'>"
    "      <arg name='revision' type='u'/>"
    "      <arg name='parent' type='i'/>"
    "    </signal>"
    "  </interface>"
    "</node>";

enum {
    MENU_ID_TOGGLE = 1,
    MENU_ID_SEP1 = 2,
    MENU_ID_AUTOSTART = 3,
    MENU_ID_SEP2 = 4,
    MENU_ID_QUIT = 5,
};

static GVariant *build_menu_item(int id, const char *label, const char *type, const char *toggle_type, int toggle_state) {
    GVariantBuilder props;
    g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
    if (type) {
        g_variant_builder_add(&props, "{sv}", "type", g_variant_new_string(type));
    }
    if (label) {
        g_variant_builder_add(&props, "{sv}", "label", g_variant_new_string(label));
        g_variant_builder_add(&props, "{sv}", "enabled", g_variant_new_boolean(TRUE));
        g_variant_builder_add(&props, "{sv}", "visible", g_variant_new_boolean(TRUE));
    }
    if (toggle_type) {
        g_variant_builder_add(&props, "{sv}", "toggle-type", g_variant_new_string(toggle_type));
        g_variant_builder_add(&props, "{sv}", "toggle-state", g_variant_new_int32(toggle_state));
    }
    GVariantBuilder children;
    g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
    return g_variant_new("(ia{sv}av)", id, &props, &children);
}

static GVariant *build_root_menu_layout(void) {
    const Strings *s = get_strings();
    GVariantBuilder root_props;
    g_variant_builder_init(&root_props, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&root_props, "{sv}", "children-display", g_variant_new_string("submenu"));

    GVariantBuilder children;
    g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
    g_variant_builder_add(&children, "v", build_menu_item(MENU_ID_TOGGLE, g_app.is_muted ? s->unmute_mic : s->mute_mic, NULL, NULL, 0));
    g_variant_builder_add(&children, "v", build_menu_item(MENU_ID_SEP1, NULL, "separator", NULL, 0));
    g_variant_builder_add(&children, "v", build_menu_item(MENU_ID_AUTOSTART, s->launch_at_login, NULL, "checkmark", is_autostart_enabled() ? 1 : 0));
    g_variant_builder_add(&children, "v", build_menu_item(MENU_ID_SEP2, NULL, "separator", NULL, 0));
    g_variant_builder_add(&children, "v", build_menu_item(MENU_ID_QUIT, s->quit, NULL, NULL, 0));

    return g_variant_new("(ia{sv}av)", 0, &root_props, &children);
}

static void sni_emit_updated(void) {
    if (!g_app.dbus) return;
    g_dbus_connection_emit_signal(g_app.dbus, NULL, "/StatusNotifierItem", "org.kde.StatusNotifierItem", "NewIcon", NULL, NULL);
    g_dbus_connection_emit_signal(g_app.dbus, NULL, "/StatusNotifierItem", "org.kde.StatusNotifierItem", "NewTitle", NULL, NULL);
}

static void menu_emit_updated(void) {
    if (!g_app.dbus) return;
    g_app.menu_revision++;
    g_dbus_connection_emit_signal(
        g_app.dbus, NULL, "/MenuBar", "com.canonical.dbusmenu", "LayoutUpdated",
        g_variant_new("(ui)", g_app.menu_revision, 0), NULL);
}

static void sni_method_call(
    GDBusConnection *conn, const gchar *sender, const gchar *path,
    const gchar *iface, const gchar *method, GVariant *params,
    GDBusMethodInvocation *inv, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)params; (void)user_data;
    if (g_strcmp0(method, "Activate") == 0 || g_strcmp0(method, "SecondaryActivate") == 0) {
        toggle_mute();
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }
    g_dbus_method_invocation_return_value(inv, NULL);
}

static GVariant *sni_get_property(
    GDBusConnection *conn, const gchar *sender, const gchar *path,
    const gchar *iface, const gchar *prop, GError **err, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)err; (void)user_data;
    const Strings *s = get_strings();
    if (g_strcmp0(prop, "Category") == 0) return g_variant_new_string("Hardware");
    if (g_strcmp0(prop, "Id") == 0) return g_variant_new_string("shutup");
    if (g_strcmp0(prop, "Title") == 0) return g_variant_new_string(g_app.is_muted ? s->title_muted : s->title_live);
    if (g_strcmp0(prop, "Status") == 0) return g_variant_new_string("Active");
    if (g_strcmp0(prop, "IconName") == 0) {
        return g_variant_new_string(g_app.is_muted ? "microphone-sensitivity-muted-symbolic" : "audio-input-microphone-symbolic");
    }
    if (g_strcmp0(prop, "ItemIsMenu") == 0) return g_variant_new_boolean(FALSE);
    if (g_strcmp0(prop, "Menu") == 0) return g_variant_new_object_path("/MenuBar");
    return NULL;
}

static void menu_method_call(
    GDBusConnection *conn, const gchar *sender, const gchar *path,
    const gchar *iface, const gchar *method, GVariant *params,
    GDBusMethodInvocation *inv, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)user_data;
    if (g_strcmp0(method, "GetLayout") == 0) {
        GVariant *layout = build_root_menu_layout();
        g_dbus_method_invocation_return_value(inv, g_variant_new("(u@(ia{sv}av))", g_app.menu_revision, layout));
        return;
    }
    if (g_strcmp0(method, "AboutToShow") == 0) {
        g_dbus_method_invocation_return_value(inv, g_variant_new("(b)", TRUE));
        return;
    }
    if (g_strcmp0(method, "Event") == 0) {
        gint32 id = 0;
        const gchar *event_id = NULL;
        g_variant_get(params, "(i&svu)", &id, &event_id, NULL, NULL);
        if (g_strcmp0(event_id, "clicked") == 0) {
            if (id == MENU_ID_TOGGLE) toggle_mute();
            else if (id == MENU_ID_AUTOSTART) set_autostart_enabled(!is_autostart_enabled());
            else if (id == MENU_ID_QUIT) g_main_loop_quit(g_app.loop);
        }
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }
    g_dbus_method_invocation_return_value(inv, NULL);
}

static GVariant *menu_get_property(
    GDBusConnection *conn, const gchar *sender, const gchar *path,
    const gchar *iface, const gchar *prop, GError **err, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)err; (void)user_data;
    if (g_strcmp0(prop, "Version") == 0) return g_variant_new_uint32(3);
    if (g_strcmp0(prop, "Status") == 0) return g_variant_new_string("normal");
    return NULL;
}

static void register_with_sni_watcher(void) {
    if (!g_app.dbus) return;
    g_dbus_connection_call(
        g_app.dbus,
        "org.kde.StatusNotifierWatcher",
        "/StatusNotifierWatcher",
        "org.kde.StatusNotifierWatcher",
        "RegisterStatusNotifierItem",
        g_variant_new("(s)", "/StatusNotifierItem"),
        NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

static void on_watcher_owner_changed(
    GDBusConnection *conn, const gchar *sender, const gchar *path,
    const gchar *iface, const gchar *signal, GVariant *params, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)signal; (void)user_data;
    const gchar *name = NULL, *old_owner = NULL, *new_owner = NULL;
    g_variant_get(params, "(&s&s&s)", &name, &old_owner, &new_owner);
    if (new_owner && *new_owner) {
        register_with_sni_watcher();
    }
}

static void init_tray_dbus(void) {
    GError *err = NULL;
    g_app.dbus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (!g_app.dbus) {
        if (err) g_error_free(err);
        return;
    }

    static const GDBusInterfaceVTable sni_vtable = {sni_method_call, sni_get_property, NULL, {0}};
    static const GDBusInterfaceVTable menu_vtable = {menu_method_call, menu_get_property, NULL, {0}};

    GDBusNodeInfo *sni_info = g_dbus_node_info_new_for_xml(kSNI_XML, NULL);
    GDBusNodeInfo *menu_info = g_dbus_node_info_new_for_xml(kDBusMenu_XML, NULL);

    g_app.sni_reg_id = g_dbus_connection_register_object(
        g_app.dbus, "/StatusNotifierItem", sni_info->interfaces[0], &sni_vtable, NULL, NULL, NULL);
    g_app.menu_reg_id = g_dbus_connection_register_object(
        g_app.dbus, "/MenuBar", menu_info->interfaces[0], &menu_vtable, NULL, NULL, NULL);

    g_dbus_node_info_unref(sni_info);
    g_dbus_node_info_unref(menu_info);

    g_app.watcher_sub_id = g_dbus_connection_signal_subscribe(
        g_app.dbus,
        "org.freedesktop.DBus",
        "org.freedesktop.DBus",
        "NameOwnerChanged",
        "/org/freedesktop/DBus",
        "org.kde.StatusNotifierWatcher",
        G_DBUS_SIGNAL_FLAGS_NONE,
        on_watcher_owner_changed,
        NULL,
        NULL);

    register_with_sni_watcher();
}

/* ---------------- Optional X11 Global Hotkey (Ctrl+Shift+M) ---------------- */

static gboolean on_x11_event(GIOChannel *ch, GIOCondition cond, gpointer data) {
    (void)ch; (void)cond; (void)data;
    if (!g_app.x11.display) return G_SOURCE_REMOVE;
    while (g_app.x11.XPending(g_app.x11.display) > 0) {
        X11Event ev;
        g_app.x11.XNextEvent(g_app.x11.display, &ev);
        if (ev.type == 2 /* KeyPress */ && ev.xkey.keycode == g_app.x11.keycode_m) {
            toggle_mute();
        }
    }
    return G_SOURCE_CONTINUE;
}

static void init_x11_hotkey(void) {
    const char *disp_env = g_getenv("DISPLAY");
    if (!disp_env || !*disp_env) return;

    void *lib = dlopen("libX11.so.6", RTLD_LAZY);
    if (!lib) return;

    typedef X11Display *(*OpenDisplayFn)(const char *);
    typedef X11Window (*DefaultRootWindowFn)(X11Display *);
    typedef X11KeyCode (*KeysymToKeycodeFn)(X11Display *, X11KeySym);
    typedef int (*GrabKeyFn)(X11Display *, int, unsigned int, X11Window, int, int, int);
    typedef int (*SyncFn)(X11Display *, int);

    OpenDisplayFn open_display = (OpenDisplayFn)dlsym(lib, "XOpenDisplay");
    DefaultRootWindowFn default_root = (DefaultRootWindowFn)dlsym(lib, "XDefaultRootWindow");
    KeysymToKeycodeFn keysym_to_keycode = (KeysymToKeycodeFn)dlsym(lib, "XKeysymToKeycode");
    GrabKeyFn grab_key = (GrabKeyFn)dlsym(lib, "XGrabKey");
    SyncFn sync_fn = (SyncFn)dlsym(lib, "XSync");

    g_app.x11.XConnectionNumber = (int (*)(X11Display *))dlsym(lib, "XConnectionNumber");
    g_app.x11.XPending = (int (*)(X11Display *))dlsym(lib, "XPending");
    g_app.x11.XNextEvent = (int (*)(X11Display *, X11Event *))dlsym(lib, "XNextEvent");
    g_app.x11.XCloseDisplay = (int (*)(X11Display *))dlsym(lib, "XCloseDisplay");

    if (!open_display || !default_root || !keysym_to_keycode || !grab_key ||
        !g_app.x11.XConnectionNumber || !g_app.x11.XPending || !g_app.x11.XNextEvent) {
        dlclose(lib);
        return;
    }

    X11Display *dpy = open_display(NULL);
    if (!dpy) {
        dlclose(lib);
        return;
    }

    X11Window root = default_root(dpy);
    X11KeyCode kc = keysym_to_keycode(dpy, 0x006d /* XK_m */);
    if (kc == 0) {
        g_app.x11.XCloseDisplay(dpy);
        dlclose(lib);
        return;
    }

    /* Grab Ctrl+Shift+M across CapsLock (LockMask=2) and NumLock (Mod2Mask=16) permutations */
    const unsigned int base_mod = 4 /* ControlMask */ | 1 /* ShiftMask */;
    const unsigned int extras[4] = {0, 2, 16, 18};
    for (int i = 0; i < 4; ++i) {
        grab_key(dpy, (int)kc, base_mod | extras[i], root, 0, 1 /* GrabModeAsync */, 1);
    }
    if (sync_fn) sync_fn(dpy, 0);

    g_app.x11.lib = lib;
    g_app.x11.display = dpy;
    g_app.x11.root = root;
    g_app.x11.keycode_m = kc;

    int xfd = g_app.x11.XConnectionNumber(dpy);
    GIOChannel *ch = g_io_channel_unix_new(xfd);
    g_app.x11.io_watch_id = g_io_add_watch(ch, G_IO_IN, on_x11_event, NULL);
    g_io_channel_unref(ch);
}

/* ---------------- UNIX Socket IPC (Single-Instance + Wayland CLI) ---------------- */

static void compute_socket_path(char *out, size_t cap) {
    const char *runtime = g_getenv("XDG_RUNTIME_DIR");
    if (runtime && *runtime) {
        snprintf(out, cap, "%s/shutup.sock", runtime);
    } else {
        snprintf(out, cap, "/tmp/shutup-%u.sock", (unsigned)getuid());
    }
}

static int send_ipc_command(const char *cmd, char *reply, size_t reply_cap) {
    char path[108] = {0};
    compute_socket_path(path, sizeof(path));

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    size_t len = strlen(cmd);
    ssize_t w = write(fd, cmd, len);
    (void)w;
    if (reply && reply_cap > 1) {
        ssize_t r = read(fd, reply, reply_cap - 1);
        reply[r > 0 ? r : 0] = '\0';
    }
    close(fd);
    return 0;
}

static gboolean on_ipc_accept(GIOChannel *ch, GIOCondition cond, gpointer data) {
    (void)ch; (void)cond; (void)data;
    int client = accept(g_app.ipc_fd, NULL, NULL);
    if (client < 0) return G_SOURCE_CONTINUE;

    char buf[32] = {0};
    ssize_t n = read(client, buf, sizeof(buf) - 1);
    if (n > 0) {
        if (strncmp(buf, "toggle", 6) == 0) toggle_mute();
        else if (strncmp(buf, "mute", 4) == 0) apply_mute_all(true);
        else if (strncmp(buf, "unmute", 6) == 0) apply_mute_all(false);
        else if (strncmp(buf, "quit", 4) == 0) g_main_loop_quit(g_app.loop);
    }
    const char *resp = g_app.is_muted ? "muted\n" : "live\n";
    ssize_t w = write(client, resp, strlen(resp));
    (void)w;
    close(client);
    return G_SOURCE_CONTINUE;
}

static bool init_ipc_server(void) {
    compute_socket_path(g_app.socket_path, sizeof(g_app.socket_path));

    /* Check if another instance is already listening */
    char probe[16] = {0};
    if (send_ipc_command("status", probe, sizeof(probe)) == 0) {
        return false;
    }

    unlink(g_app.socket_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd < 0) return true;

    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, g_app.socket_path, sizeof(addr.sun_path) - 1);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 8) != 0) {
        close(fd);
        return true;
    }

    chmod(g_app.socket_path, 0600);
    g_app.ipc_fd = fd;
    GIOChannel *ch = g_io_channel_unix_new(fd);
    g_app.ipc_watch_id = g_io_add_watch(ch, G_IO_IN, on_ipc_accept, NULL);
    g_io_channel_unref(ch);
    return true;
}

static gboolean on_signal_quit(gpointer data) {
    (void)data;
    if (g_app.loop) g_main_loop_quit(g_app.loop);
    return G_SOURCE_REMOVE;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        const char *arg = argv[1];
        const char *cmd = NULL;
        if (strcmp(arg, "--toggle") == 0 || strcmp(arg, "-t") == 0) cmd = "toggle";
        else if (strcmp(arg, "--mute") == 0) cmd = "mute";
        else if (strcmp(arg, "--unmute") == 0) cmd = "unmute";
        else if (strcmp(arg, "--status") == 0) cmd = "status";
        else if (strcmp(arg, "--quit") == 0) cmd = "quit";
        else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            printf("Shutup — ultra-lightweight system microphone mute toggle\n"
                   "Usage: shutup [--toggle | --mute | --unmute | --status | --quit]\n");
            return 0;
        }
        if (cmd) {
            char reply[32] = {0};
            if (send_ipc_command(cmd, reply, sizeof(reply)) == 0) {
                fputs(reply, stdout);
                return 0;
            }
            fprintf(stderr, "shutup daemon is not running\n");
            return 1;
        }
    }

    if (!init_ipc_server()) {
        /* Already running: single-instance guard exits cleanly */
        return 0;
    }

    g_app.ipc_fd = g_app.ipc_fd;
    g_app.sources = g_array_new(FALSE, TRUE, sizeof(AudioSource));
    g_app.loop = g_main_loop_new(NULL, FALSE);

    g_unix_signal_add(SIGINT, on_signal_quit, NULL);
    g_unix_signal_add(SIGTERM, on_signal_quit, NULL);

    g_app.pa_ml = pa_glib_mainloop_new(NULL);
    connect_pulse();
    init_tray_dbus();
    init_x11_hotkey();

    g_main_loop_run(g_app.loop);

    /* Clean teardown */
    if (g_app.x11.io_watch_id) g_source_remove(g_app.x11.io_watch_id);
    if (g_app.x11.display) g_app.x11.XCloseDisplay(g_app.x11.display);
    if (g_app.x11.lib) dlclose(g_app.x11.lib);

    if (g_app.ipc_watch_id) g_source_remove(g_app.ipc_watch_id);
    if (g_app.ipc_fd > 0) close(g_app.ipc_fd);
    if (g_app.socket_path[0]) unlink(g_app.socket_path);

    if (g_app.dbus) {
        if (g_app.watcher_sub_id) g_dbus_connection_signal_unsubscribe(g_app.dbus, g_app.watcher_sub_id);
        if (g_app.sni_reg_id) g_dbus_connection_unregister_object(g_app.dbus, g_app.sni_reg_id);
        if (g_app.menu_reg_id) g_dbus_connection_unregister_object(g_app.dbus, g_app.menu_reg_id);
        g_object_unref(g_app.dbus);
    }
    if (g_app.pa_ctx) {
        pa_context_disconnect(g_app.pa_ctx);
        pa_context_unref(g_app.pa_ctx);
    }
    if (g_app.pa_ml) pa_glib_mainloop_free(g_app.pa_ml);

    clear_sources();
    g_array_free(g_app.sources, TRUE);
    g_free(g_app.default_source_name);
    g_main_loop_unref(g_app.loop);
    return 0;
}
