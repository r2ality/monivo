/* Runtime preferences and the native GTK settings dialog. */
#include "config.h"
#include "browser.h"

#include <glib/gstdio.h>
#include <string.h>

#ifndef DATADIR
#define DATADIR "/usr/local/share/monivo"
#endif

MonivoConfig config;

static const char *theme_names[] = { "GTK", "Qt", "Dark", "AMOLED", "Light", NULL };
static const char *theme_ids[] = { "gtk", "qt", "dark", "amoled", "light", NULL };
static const char *default_engines[] = {
    "DuckDuckGo|https://duckduckgo.com/?q=%s",
    "4get|https://4get.ca/web?s=%s",
    "Mojeek|https://www.mojeek.com/search?q=%s",
    "Brave|https://search.brave.com/search?q=%s",
    "Startpage|https://www.startpage.com/do/search?q=%s",
    "SearXNG|https://searx.be/search?q=%s",
    NULL
};

static void search_engine_free(gpointer data)
{
    SearchEngine *engine = data;
    if (!engine) return;
    g_free(engine->name);
    g_free(engine->url);
    g_free(engine);
}

static SearchEngine *search_engine_new(const char *name, const char *url)
{
    SearchEngine *engine = g_new0(SearchEngine, 1);
    engine->name = g_strdup(name);
    engine->url = g_strdup(url);
    return engine;
}

static GPtrArray *engine_array_new(void)
{
    return g_ptr_array_new_with_free_func(search_engine_free);
}


static gboolean valid_timezone(const char *timezone)
{
    if (!timezone || !*timezone) return TRUE;
    if (strstr(timezone, "..") || timezone[0] == '/') return FALSE;
    for (const char *p = timezone; *p; p++)
        if (!(g_ascii_isalnum(*p) || strchr("_/-+:", *p))) return FALSE;
    const char *tzdir = g_getenv("TZDIR");
    if (tzdir && *tzdir) {
        char *zone_path = g_build_filename(tzdir, timezone, NULL);
        gboolean found = g_file_test(zone_path, G_FILE_TEST_EXISTS);
        g_free(zone_path);
        if (found) return TRUE;
    }
    const char *zone_dirs[] = {
        "/usr/share/zoneinfo",
        "/etc/zoneinfo",
        "/usr/share/lib/zoneinfo",
        NULL
    };
    for (guint i = 0; zone_dirs[i]; i++) {
        char *zone_path = g_build_filename(zone_dirs[i], timezone, NULL);
        gboolean found = g_file_test(zone_path, G_FILE_TEST_EXISTS);
        g_free(zone_path);
        if (found) return TRUE;
    }
    return FALSE;
}

static gboolean valid_engine_url(const char *url)
{
    if (!url || !(g_str_has_prefix(url, "https://") || g_str_has_prefix(url, "http://"))) return FALSE;
    const char *marker = strstr(url, "%s");
    return marker && !strstr(marker + 2, "%s");
}

static char *config_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "monivo", "config.ini", NULL);
}

static char *default_filter_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "monivo", "filters.txt", NULL);
}

static void ensure_default_filter_file(void)
{
    char *path = default_filter_path();
    if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
        char *source = g_build_filename("filters", "default.txt", NULL);
        if (!g_file_test(source, G_FILE_TEST_EXISTS)) {
            g_free(source);
            source = g_build_filename(DATADIR, "filters", "default.txt", NULL);
        }
        char *contents = NULL;
        gsize length = 0;
        if (g_file_get_contents(source, &contents, &length, NULL)) {
            char *dir = g_path_get_dirname(path);
            g_mkdir_with_parents(dir, 0700);
            g_file_set_contents(path, contents, (gssize)length, NULL);
            g_free(dir);
            g_free(contents);
        }
        g_free(source);
    }
    config.adblock_list = path;
}

static void config_defaults(void)
{
    config.engines = engine_array_new();
    for (int i = 0; default_engines[i]; i++) {
        char **parts = g_strsplit(default_engines[i], "|", 2);
        if (parts[0] && parts[1])
            g_ptr_array_add(config.engines, search_engine_new(parts[0], parts[1]));
        g_strfreev(parts);
    }
    config.default_engine = 0;
    config.adblock_enabled = TRUE;
    config.noscript_enabled = TRUE;
    config.noscript_mode = 0;
    config.timezone = g_strdup("UTC");
    config.languages = g_strdup("en-US,en");
    config.canvas_mode = 1;
    config.user_agent_enabled = FALSE;
    config.user_agent = g_strdup("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/155.0.0.0 Safari/537.36");
    config.theme = MONIVO_THEME_GTK;
    config.window_width = 1000;
    config.window_height = 720;
    config.download_dir = g_strdup("");
    config.always_use_download_dir = FALSE;
    ensure_default_filter_file();
}

static void replace_string(char **target, const char *value)
{
    g_free(*target);
    *target = g_strdup(value ? value : "");
}

void config_init(void)
{
    config_defaults();
    char *path = config_path();
    GKeyFile *kf = g_key_file_new();
    GError *error = NULL;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &error)) {
        g_clear_error(&error);
        g_key_file_unref(kf);
        g_free(path);
        return;
    }

    config.adblock_enabled = g_key_file_get_boolean(kf, "privacy", "adblock", NULL) ? TRUE :
                             (g_key_file_has_key(kf, "privacy", "adblock", NULL) ? FALSE : TRUE);
    config.noscript_enabled = g_key_file_has_key(kf, "privacy", "noscript", NULL)
        ? g_key_file_get_boolean(kf, "privacy", "noscript", NULL) : TRUE;
    config.noscript_mode = g_key_file_get_integer(kf, "privacy", "noscript-mode", NULL) == 1 ? 1 : 0;

    char *value = g_key_file_get_string(kf, "privacy", "filter-list", NULL);
    if (value) replace_string(&config.adblock_list, value);
    g_free(value);
    value = g_key_file_get_string(kf, "privacy", "timezone", NULL);
    if (value && valid_timezone(value)) replace_string(&config.timezone, value);
    g_free(value);
    value = g_key_file_get_string(kf, "privacy", "languages", NULL);
    if (value) replace_string(&config.languages, value);
    g_free(value);
    value = g_key_file_get_string(kf, "privacy", "canvas", NULL);
    if (value) {
        config.canvas_mode = !g_ascii_strcasecmp(value, "noise") ? 2 :
                             !g_ascii_strcasecmp(value, "off") ? 0 : 1;
    }
    g_free(value);
    config.user_agent_enabled = g_key_file_get_boolean(kf, "privacy", "user-agent-enabled", NULL);
    value = g_key_file_get_string(kf, "privacy", "user-agent", NULL);
    if (value) replace_string(&config.user_agent, value);
    g_free(value);

    value = g_key_file_get_string(kf, "appearance", "theme", NULL);
    if (value) {
        for (int i = 0; theme_ids[i]; i++)
            if (!g_ascii_strcasecmp(value, theme_ids[i])) config.theme = (MonivoTheme)i;
    }
    g_free(value);
    if (g_key_file_has_key(kf, "window", "width", NULL))
        config.window_width = CLAMP(g_key_file_get_integer(kf, "window", "width", NULL), 640, 4096);
    if (g_key_file_has_key(kf, "window", "height", NULL))
        config.window_height = CLAMP(g_key_file_get_integer(kf, "window", "height", NULL), 420, 4096);
    value = g_key_file_get_string(kf, "general", "download-dir", NULL);
    if (value) replace_string(&config.download_dir, value);
    g_free(value);
    if (g_key_file_has_key(kf, "general", "always-use-download-dir", NULL))
        config.always_use_download_dir = g_key_file_get_boolean(kf, "general", "always-use-download-dir", NULL);

    gsize n_engines = 0;
    gchar **saved_engines = g_key_file_get_string_list(kf, "search", "engines", &n_engines, NULL);
    if (saved_engines && n_engines) {
        GPtrArray *loaded = engine_array_new();
        for (gsize i = 0; i < n_engines; i++) {
            char **parts = g_strsplit(saved_engines[i], "|", 2);
            if (parts[0] && parts[1] && *parts[0] && valid_engine_url(parts[1]))
                g_ptr_array_add(loaded, search_engine_new(parts[0], parts[1]));
            g_strfreev(parts);
        }
        if (loaded->len) {
            g_ptr_array_unref(config.engines);
            config.engines = loaded;
        } else {
            g_ptr_array_unref(loaded);
        }
    }
    g_strfreev(saved_engines);
    config.default_engine = g_key_file_get_integer(kf, "search", "default", NULL);
    if (config.default_engine < 0 || config.default_engine >= (int)config.engines->len)
        config.default_engine = 0;

    g_key_file_unref(kf);
    g_free(path);
}

void config_save(void)
{
    GKeyFile *kf = g_key_file_new();
    g_key_file_set_boolean(kf, "privacy", "adblock", config.adblock_enabled);
    g_key_file_set_boolean(kf, "privacy", "noscript", config.noscript_enabled);
    g_key_file_set_integer(kf, "privacy", "noscript-mode", config.noscript_mode);
    g_key_file_set_string(kf, "privacy", "filter-list", config.adblock_list ? config.adblock_list : "");
    g_key_file_set_string(kf, "privacy", "timezone", config.timezone ? config.timezone : "");
    g_key_file_set_string(kf, "privacy", "languages", config.languages ? config.languages : "");
    g_key_file_set_string(kf, "privacy", "canvas", config.canvas_mode == 2 ? "noise" :
                          config.canvas_mode == 0 ? "off" : "block");
    g_key_file_set_boolean(kf, "privacy", "user-agent-enabled", config.user_agent_enabled);
    g_key_file_set_string(kf, "privacy", "user-agent", config.user_agent ? config.user_agent : "");
    g_key_file_set_string(kf, "appearance", "theme", theme_ids[config.theme]);
    g_key_file_set_integer(kf, "window", "width", config.window_width);
    g_key_file_set_integer(kf, "window", "height", config.window_height);
    g_key_file_set_string(kf, "general", "download-dir", config.download_dir ? config.download_dir : "");
    g_key_file_set_boolean(kf, "general", "always-use-download-dir", config.always_use_download_dir);

    gsize n = config.engines ? config.engines->len : 0;
    gchar **engines = g_new0(gchar *, n + 1);
    for (gsize i = 0; i < n; i++) {
        SearchEngine *engine = g_ptr_array_index(config.engines, i);
        engines[i] = g_strdup_printf("%s|%s", engine->name, engine->url);
    }
    g_key_file_set_string_list(kf, "search", "engines", (const gchar * const *)engines, n);
    g_key_file_set_integer(kf, "search", "default", config.default_engine);
    g_strfreev(engines);

    gsize length = 0;
    char *data = g_key_file_to_data(kf, &length, NULL);
    char *path = config_path();
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    if (g_file_set_contents(path, data, (gssize)length, NULL))
        g_chmod(path, 0600);
    g_free(dir);
    g_free(path);
    g_free(data);
    g_key_file_unref(kf);
}

const char *config_theme_id(void)
{
    return theme_ids[config.theme];
}

gboolean config_theme_is_dark(void)
{
    return config.theme == MONIVO_THEME_DARK || config.theme == MONIVO_THEME_AMOLED;
}

static void grid_add_row(GtkWidget *grid, int row, const char *label, GtkWidget *control)
{
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_widget_set_valign(l, GTK_ALIGN_CENTER);
    gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
    gtk_widget_set_hexpand(control, TRUE);
    gtk_grid_attach(GTK_GRID(grid), control, 1, row, 1, 1);
}

static GtkWidget *make_entry(const char *value, const char *placeholder)
{
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), value ? value : "");
    if (placeholder) gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder);
    return entry;
}

static void on_choose_download_folder(GtkButton *button, gpointer data)
{
    GtkWidget *entry = GTK_WIDGET(data);
    GtkWidget *parent = gtk_widget_get_toplevel(GTK_WIDGET(button));
    GtkWidget *chooser = gtk_file_chooser_dialog_new(
        "Choose download folder",
        GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL,
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "Cancel", GTK_RESPONSE_CANCEL,
        "Select", GTK_RESPONSE_ACCEPT,
        NULL);
    const char *current = gtk_entry_get_text(GTK_ENTRY(entry));
    if (current && *current)
        (void)gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser), current);
    else {
        const char *downloads = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
        if (downloads)
            (void)gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser), downloads);
    }

    if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
        char *folder = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
        if (folder) {
            gtk_entry_set_text(GTK_ENTRY(entry), folder);
            g_free(folder);
        }
    }
    gtk_widget_destroy(chooser);
}

static char *text_view_string(GtkWidget *view)
{
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

static gboolean parse_engine_lines(const char *text, GPtrArray **out, char **message)
{
    GPtrArray *engines = engine_array_new();
    char **lines = g_strsplit(text ? text : "", "\n", -1);
    for (int i = 0; lines[i]; i++) {
        char *line = g_strstrip(lines[i]);
        if (!*line || *line == '#') continue;
        char *sep = strchr(line, '|');
        if (!sep) {
            *message = g_strdup_printf("Search engine line %d must use Name|https://example.com/?q=%%s", i + 1);
            g_strfreev(lines);
            g_ptr_array_unref(engines);
            return FALSE;
        }
        *sep = '\0';
        char *name = g_strstrip(line);
        char *url = g_strstrip(sep + 1);
        if (!*name || !valid_engine_url(url)) {
            *message = g_strdup_printf("Search engine line %d needs a name and a URL with exactly one %%s", i + 1);
            g_strfreev(lines);
            g_ptr_array_unref(engines);
            return FALSE;
        }
        g_ptr_array_add(engines, search_engine_new(name, url));
    }
    g_strfreev(lines);
    if (!engines->len) {
        *message = g_strdup("Add at least one search engine.");
        g_ptr_array_unref(engines);
        return FALSE;
    }
    *out = engines;
    return TRUE;
}

/* ---- adblock update button ---- */

/* Ads need JavaScript, so there is nothing to update while NoScript Strict has it switched off. */
static gboolean javascript_is_off(gboolean noscript_on, int noscript_mode)
{
    return noscript_on && noscript_mode == 1;
}

typedef struct {
    GtkWidget *dialog, *button, *note, *noscript, *ns_mode, *adblock, *filter_text;
    gboolean alive;                 /* cleared when the dialog is destroyed mid-download */
} UpdateUi;

static void update_ui_refresh(UpdateUi *ui)
{
    gboolean js_off = javascript_is_off(
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ui->noscript)),
        gtk_combo_box_get_active(GTK_COMBO_BOX(ui->ns_mode)));
    gtk_widget_set_sensitive(ui->button, !js_off && !adblock_update_running());
    gtk_widget_set_tooltip_text(ui->button, js_off
        ? "Disabled: NoScript Strict mode turns JavaScript off, and ads need JavaScript to run."
        : "Download EasyList and EasyPrivacy and apply them now.");
}

static void on_update_ui_changed(GtkWidget *widget, gpointer data)
{
    update_ui_refresh(data);
}

static void on_update_ui_destroy(GtkWidget *widget, gpointer data)
{
    ((UpdateUi *)data)->alive = FALSE;
}

/* Add any filter path the update put in the config to the dialog's list, without
   touching what the user has typed there. */
static void filter_buffer_merge(GtkWidget *text_view, const char *paths)
{
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_view));
    char *current = text_view_string(text_view);
    char **have = g_strsplit(current, "\n", -1);
    char **want = g_strsplit(paths ? paths : "", "\n", -1);
    for (int i = 0; want[i]; i++) {
        char *path = g_strstrip(want[i]);
        if (!*path) continue;
        gboolean found = FALSE;
        for (int j = 0; have[j]; j++)
            if (!strcmp(g_strstrip(have[j]), path)) found = TRUE;
        if (found) continue;
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert(buffer, &end, *current ? "\n" : "", -1);
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert(buffer, &end, path, -1);
        g_free(current);
        current = text_view_string(text_view);
    }
    g_strfreev(have);
    g_strfreev(want);
    g_free(current);
}

static void on_adblock_update_done(gboolean ok, const char *message, gpointer data)
{
    UpdateUi *ui = data;
    if (!ui->alive) return;         /* dialog already closed; the status bar has the result */
    gtk_label_set_text(GTK_LABEL(ui->note), message);
    if (ok) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ui->adblock), TRUE);
        filter_buffer_merge(ui->filter_text, config.adblock_list);
    }
    update_ui_refresh(ui);
}

static void on_adblock_update_clicked(GtkButton *button, gpointer data)
{
    UpdateUi *ui = data;
    gtk_label_set_text(GTK_LABEL(ui->note), "Downloading…");
    adblock_update_start(on_adblock_update_done, ui);
    update_ui_refresh(ui);
}

void config_show_dialog(void)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Monivo settings", GTK_WINDOW(win),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Cancel", GTK_RESPONSE_CANCEL,
        "Apply", GTK_RESPONSE_APPLY,
        "Done", GTK_RESPONSE_OK, NULL);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 620, 620);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *notebook = gtk_notebook_new();
    gtk_container_set_border_width(GTK_CONTAINER(notebook), 14);
    gtk_box_pack_start(GTK_BOX(content), notebook, TRUE, TRUE, 0);

    /* General / interface */
    GtkWidget *general = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(general), 10);
    gtk_grid_set_column_spacing(GTK_GRID(general), 16);
    gtk_container_set_border_width(GTK_CONTAINER(general), 8);

    GtkWidget *theme = gtk_combo_box_text_new();
    gtk_widget_set_tooltip_text(theme, "Qt is a Qt/Fusion-inspired GTK style; the browser remains a GTK application.");
    for (int i = 0; theme_names[i]; i++) gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(theme), theme_names[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(theme), config.theme);
    grid_add_row(general, 0, "Theme", theme);

    GtkWidget *download_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    GtkWidget *download_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *download = make_entry(config.download_dir, "Default: system Downloads folder");
    GtkWidget *download_browse = gtk_button_new_with_label("Browse…");
    gtk_widget_set_tooltip_text(download_browse, "Choose the folder used as the default download location");
    g_signal_connect(download_browse, "clicked", G_CALLBACK(on_choose_download_folder), download);
    gtk_box_pack_start(GTK_BOX(download_row), download, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(download_row), download_browse, FALSE, FALSE, 0);
    GtkWidget *always_download = gtk_check_button_new_with_label("Always use this path (do not ask for each download)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(always_download), config.always_use_download_dir);
    gtk_box_pack_start(GTK_BOX(download_box), download_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(download_box), always_download, FALSE, FALSE, 0);
    grid_add_row(general, 1, "Download location", download_box);

    SearchEngine *current_engine = config.engines->len
        ? g_ptr_array_index(config.engines, config.default_engine) : NULL;
    GtkWidget *default_engine = make_entry(current_engine ? current_engine->name : "DuckDuckGo",
                                            "Name of the default search engine below");
    grid_add_row(general, 2, "Default search", default_engine);

    GtkWidget *engine_text = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(engine_text), GTK_WRAP_NONE);
    GtkTextBuffer *engine_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(engine_text));
    GString *engine_contents = g_string_new(NULL);
    for (guint i = 0; i < config.engines->len; i++) {
        SearchEngine *engine = g_ptr_array_index(config.engines, i);
        g_string_append_printf(engine_contents, "%s|%s\n", engine->name, engine->url);
    }
    gtk_text_buffer_set_text(engine_buffer, engine_contents->str, -1);
    g_string_free(engine_contents, TRUE);
    GtkWidget *engine_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(engine_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(engine_scroll, -1, 160);
    gtk_container_add(GTK_CONTAINER(engine_scroll), engine_text);
    grid_add_row(general, 3, "Search engines", engine_scroll);
    GtkWidget *engine_hint = gtk_label_new("One per line: Name|https://search.example/?q=%s");
    gtk_widget_set_halign(engine_hint, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(engine_hint), "dim-label");
    gtk_grid_attach(GTK_GRID(general), engine_hint, 1, 4, 1, 1);

    GtkWidget *size_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *width = gtk_spin_button_new_with_range(640, 4096, 20);
    GtkWidget *height = gtk_spin_button_new_with_range(420, 4096, 20);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(width), config.window_width);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(height), config.window_height);
    gtk_box_pack_start(GTK_BOX(size_box), gtk_label_new("Width"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(size_box), width, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(size_box), gtk_label_new("Height"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(size_box), height, TRUE, TRUE, 0);
    grid_add_row(general, 5, "Window size", size_box);

    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), general, gtk_label_new("General"));

    /* Privacy and security */
    GtkWidget *privacy = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(privacy), 10);
    gtk_grid_set_column_spacing(GTK_GRID(privacy), 16);
    gtk_container_set_border_width(GTK_CONTAINER(privacy), 8);

    GtkWidget *adblock = gtk_check_button_new_with_label("Block ads and common trackers");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(adblock), config.adblock_enabled);
    gtk_grid_attach(GTK_GRID(privacy), adblock, 0, 0, 2, 1);

    GtkWidget *filter_text = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(filter_text), GTK_WRAP_NONE);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(filter_text)),
        config.adblock_list ? config.adblock_list : "", -1);
    GtkWidget *filter_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(filter_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(filter_scroll, -1, 100);
    gtk_container_add(GTK_CONTAINER(filter_scroll), filter_text);
    grid_add_row(privacy, 1, "Filter lists", filter_scroll);
    GtkWidget *filter_hint = gtk_label_new("One path per line. All listed files are loaded.");
    gtk_widget_set_halign(filter_hint, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(filter_hint), "dim-label");
    gtk_grid_attach(GTK_GRID(privacy), filter_hint, 1, 2, 1, 1);

    GtkWidget *update_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *update_button = gtk_button_new_with_label("Adblock update");
    GtkWidget *update_note = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(update_note), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(update_note), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(update_note), "dim-label");
    gtk_box_pack_start(GTK_BOX(update_box), update_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(update_box), update_note, TRUE, TRUE, 0);
    gtk_grid_attach(GTK_GRID(privacy), update_box, 1, 3, 1, 1);

    GtkWidget *noscript = gtk_check_button_new_with_label("Enable NoScript-style restrictions");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(noscript), config.noscript_enabled);
    gtk_grid_attach(GTK_GRID(privacy), noscript, 0, 4, 2, 1);

    GtkWidget *ns_mode = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ns_mode), "Standard — scripts allowed, popups blocked");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ns_mode), "Strict — static pages only");
    gtk_combo_box_set_active(GTK_COMBO_BOX(ns_mode), config.noscript_mode);
    grid_add_row(privacy, 5, "NoScript mode", ns_mode);

    /* The update button follows the NoScript widgets live, before Apply is pressed. */
    UpdateUi *update_ui = g_new0(UpdateUi, 1);
    update_ui->dialog = dialog;
    update_ui->button = update_button;
    update_ui->note = update_note;
    update_ui->noscript = noscript;
    update_ui->ns_mode = ns_mode;
    update_ui->adblock = adblock;
    update_ui->filter_text = filter_text;
    update_ui->alive = TRUE;
    update_ui_refresh(update_ui);
    g_signal_connect(update_button, "clicked", G_CALLBACK(on_adblock_update_clicked), update_ui);
    g_signal_connect(noscript, "toggled", G_CALLBACK(on_update_ui_changed), update_ui);
    g_signal_connect(ns_mode, "changed", G_CALLBACK(on_update_ui_changed), update_ui);
    g_signal_connect(dialog, "destroy", G_CALLBACK(on_update_ui_destroy), update_ui);

    GtkWidget *timezone = make_entry(config.timezone, "Empty uses your system timezone");
    grid_add_row(privacy, 6, "Reported timezone", timezone);
    GtkWidget *timezone_note = gtk_label_new("A timezone change is saved immediately but takes full effect after restarting Monivo.");
    gtk_widget_set_halign(timezone_note, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(timezone_note), "dim-label");
    gtk_grid_attach(GTK_GRID(privacy), timezone_note, 1, 7, 1, 1);

    GtkWidget *languages = make_entry(config.languages, "Example: en-US,en");
    grid_add_row(privacy, 8, "Languages", languages);

    GtkWidget *canvas = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(canvas), "Off");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(canvas), "Block canvas readback");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(canvas), "Per-session canvas noise");
    gtk_combo_box_set_active(GTK_COMBO_BOX(canvas), config.canvas_mode);
    grid_add_row(privacy, 9, "Canvas protection", canvas);

    GtkWidget *ua_enabled = gtk_check_button_new_with_label("Use a custom User-Agent (may increase fingerprintability)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ua_enabled), config.user_agent_enabled);
    gtk_grid_attach(GTK_GRID(privacy), ua_enabled, 0, 10, 2, 1);
    GtkWidget *ua = make_entry(config.user_agent, "User-Agent string");
    grid_add_row(privacy, 11, "User-Agent", ua);

    GtkWidget *security_note = gtk_label_new("Permissions are denied by default. TLS errors are never bypassed. WebKit Intelligent Tracking Prevention is enabled; persistent HTTP-auth credentials, WebRTC, WebGL, local storage, IndexedDB, offline app cache, DNS prefetching, modal dialogs and page cache are disabled.");
    gtk_label_set_line_wrap(GTK_LABEL(security_note), TRUE);
    gtk_widget_set_halign(security_note, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(security_note), "dim-label");
    gtk_grid_attach(GTK_GRID(privacy), security_note, 0, 12, 2, 1);

    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), privacy, gtk_label_new("Privacy & security"));
    gtk_widget_show_all(dialog);

    for (;;) {
        gint response = gtk_dialog_run(GTK_DIALOG(dialog));
        if (response != GTK_RESPONSE_APPLY && response != GTK_RESPONSE_OK) break;

        GPtrArray *new_engines = NULL;
        char *error_message = NULL;
        char *engine_source = text_view_string(engine_text);
        if (!parse_engine_lines(engine_source, &new_engines, &error_message)) {
            GtkWidget *message = gtk_message_dialog_new(GTK_WINDOW(dialog), GTK_DIALOG_MODAL,
                GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", error_message);
            gtk_dialog_run(GTK_DIALOG(message));
            gtk_widget_destroy(message);
            g_free(error_message);
            g_free(engine_source);
            continue;
        }
        g_free(engine_source);

        const char *timezone_value = gtk_entry_get_text(GTK_ENTRY(timezone));
        if (!valid_timezone(timezone_value)) {
            GtkWidget *message = gtk_message_dialog_new(GTK_WINDOW(dialog), GTK_DIALOG_MODAL,
                GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
                "Timezone '%s' was not found under /usr/share/zoneinfo.", timezone_value);
            gtk_dialog_run(GTK_DIALOG(message));
            gtk_widget_destroy(message);
            g_ptr_array_unref(new_engines);
            continue;
        }

        const char *default_name = gtk_entry_get_text(GTK_ENTRY(default_engine));
        int selected_engine = -1;
        for (guint i = 0; i < new_engines->len; i++) {
            SearchEngine *candidate = g_ptr_array_index(new_engines, i);
            if (!g_ascii_strcasecmp(candidate->name, default_name)) {
                selected_engine = (int)i;
                break;
            }
        }
        if (selected_engine < 0) {
            GtkWidget *message = gtk_message_dialog_new(GTK_WINDOW(dialog), GTK_DIALOG_MODAL,
                GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
                "Default search engine '%s' is not in the search engine list.", default_name);
            gtk_dialog_run(GTK_DIALOG(message));
            gtk_widget_destroy(message);
            g_ptr_array_unref(new_engines);
            continue;
        }
        g_ptr_array_unref(config.engines);
        config.engines = new_engines;
        config.default_engine = selected_engine;

        config.theme = (MonivoTheme)CLAMP(gtk_combo_box_get_active(GTK_COMBO_BOX(theme)), 0, 4);
        replace_string(&config.download_dir, gtk_entry_get_text(GTK_ENTRY(download)));
        config.always_use_download_dir = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(always_download));
        config.window_width = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(width));
        config.window_height = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(height));
        config.adblock_enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(adblock));
        char *filter_paths = text_view_string(filter_text);
        replace_string(&config.adblock_list, filter_paths);
        g_free(filter_paths);
        config.noscript_enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(noscript));
        config.noscript_mode = gtk_combo_box_get_active(GTK_COMBO_BOX(ns_mode)) == 1 ? 1 : 0;
        replace_string(&config.timezone, timezone_value);
        replace_string(&config.languages, gtk_entry_get_text(GTK_ENTRY(languages)));
        config.canvas_mode = CLAMP(gtk_combo_box_get_active(GTK_COMBO_BOX(canvas)), 0, 2);
        config.user_agent_enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ua_enabled));
        replace_string(&config.user_agent, gtk_entry_get_text(GTK_ENTRY(ua)));

        config_save();
        browser_apply_config(TRUE);
        if (response == GTK_RESPONSE_OK) break;
    }
    gtk_widget_destroy(dialog);
    /* "destroy" cleared ui->alive. If an update is still downloading, its callback
       still holds the struct, so only free it when nothing is in flight. */
    if (!adblock_update_running()) g_free(update_ui);
}
