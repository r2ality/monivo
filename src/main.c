#define _POSIX_C_SOURCE 200809L
/* Monivo - compact privacy-first browser (GTK3 + WebKitGTK 4.1 / libsoup 3). */
#include <gtk/gtk.h>
#include <webkit2/webkit2.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <glib/gstdio.h>

#include "browser.h"

#ifndef DATADIR
#define DATADIR "/usr/local/share/monivo"
#endif

GtkWidget *win, *status;
GtkWidget *tab_box, *tab_scroller, *content_stack;
WebKitWebView *view = NULL;
WebKitWebContext *ctx = NULL;
WebKitUserContentManager *ucm = NULL;

static WebKitUserContentFilterStore *filter_store;
static WebKitUserContentFilter *ns_filter[2];
static WebKitUserContentFilter *adblock_filter;
static WebKitUserContentFilter *ns_added;
static gboolean adblock_added;
static char *adblock_id;
static char *start_uri;
static int startup_pending;
static gboolean reload_after_adblock;
static GtkCssProvider *active_css;
static char *initial_timezone;
static gboolean system_prefer_dark;
static gboolean system_theme_captured;
static GtkWidget *progress_label;
static GtkWidget *url_label, *scroll_label, *tabpos_label;
static GtkWidget *command_box;
static GtkWidget *command_entry;
static guint message_timer;
static guint scroll_timer;
static gboolean page_loading;
static double page_progress;
static GPtrArray *active_downloads;
static void set_preferred_languages(const char *value);
static void progress_render(void);
static void status_message(const char *message);

/* ---------- runtime assets ---------- */

static char *load_asset(const char *name)
{
    char *path = g_build_filename("assets", name, NULL);
    char *contents = NULL;
    if (!g_file_get_contents(path, &contents, NULL, NULL)) {
        g_free(path);
        path = g_build_filename(DATADIR, name, NULL);
        if (!g_file_get_contents(path, &contents, NULL, NULL)) {
            g_free(path);
            return NULL;
        }
    }
    g_free(path);
    return contents;
}

/* ---------- command navigation: URL or configured search ---------- */

static char *resolve_input(const char *text)
{
    char *s = g_strstrip(g_strdup(text));
    char *uri = NULL;
    if (!*s) {
        g_free(s);
        return NULL;
    }

    if (!strchr(s, ' ')) {
        if (!strcmp(s, "monivo:about"))
            uri = g_strdup(HOME_URI);
        else if (strstr(s, "://") || g_str_has_prefix(s, "about:") ||
                 g_str_has_prefix(s, "data:") || g_str_has_prefix(s, "file:"))
            uri = g_strdup(s);
        else if (g_str_has_prefix(s, "localhost"))
            uri = g_strconcat("http://", s, NULL);
        else if (strchr(s, '.'))
            uri = g_strconcat("https://", s, NULL);
    }

    if (!uri) {
        int index = config.default_engine;
        if (!config.engines || index < 0 || index >= (int)config.engines->len) index = 0;
        SearchEngine *engine = config.engines && config.engines->len
            ? g_ptr_array_index(config.engines, index) : NULL;
        if (engine && engine->url) {
            const char *marker = strstr(engine->url, "%s");
            if (marker) {
                char *prefix = g_strndup(engine->url, marker - engine->url);
                char *suffix = g_strdup(marker + 2);
                char *escaped = g_uri_escape_string(s, NULL, FALSE);
                uri = g_strconcat(prefix, escaped, suffix, NULL);
                g_free(prefix);
                g_free(suffix);
                g_free(escaped);
            }
        }
    }
    g_free(s);
    return uri;
}

void focus_command(void)
{
    browser_command_prompt_open();
    if (command_entry) {
        gtk_entry_set_text(GTK_ENTRY(command_entry), "open ");
        gtk_editable_set_position(GTK_EDITABLE(command_entry), -1);
    }
}

/* ---------- homepage ---------- */

static void on_scheme(WebKitURISchemeRequest *req, gpointer u)
{
    char *source = load_asset("index.html");
    if (!source) source = g_strdup("<!doctype html><title>Monivo</title><h1>Monivo</h1>");
    const char *theme = config.theme == MONIVO_THEME_AMOLED ? "amoled" :
                        (config_theme_is_dark() ||
                         (config.theme == MONIVO_THEME_GTK && system_prefer_dark)) ? "dark" : "light";
    const char *marker = strstr(source, "@THEME@");
    char *html = marker
        ? g_strdup_printf("%.*s%s%s", (int)(marker - source), source, theme, marker + 7)
        : g_strdup(source);
    gsize len = strlen(html);
    GInputStream *stream = g_memory_input_stream_new_from_data(html, len, g_free);
    webkit_uri_scheme_request_finish(req, stream, (gssize)len, "text/html");
    g_object_unref(stream);
    g_free(source);
}

/* ---------- downloads + qutebrowser-like TUI progress ---------- */

typedef struct {
    WebKitDownload *download;
    char *filename;
    char *path;
    guint64 received;
    guint64 total;
    gboolean failed;
} DownloadInfo;

static void download_info_free(gpointer data)
{
    DownloadInfo *info = data;
    if (!info) return;
    if (info->download) g_object_unref(info->download);
    g_free(info->filename);
    g_free(info->path);
    g_free(info);
}

static DownloadInfo *download_info_find(WebKitDownload *download)
{
    for (guint i = 0; active_downloads && i < active_downloads->len; i++) {
        DownloadInfo *info = g_ptr_array_index(active_downloads, i);
        if (info->download == download) return info;
    }
    return NULL;
}

static char *download_dir(void)
{
    if (config.download_dir && *config.download_dir) {
        if (!strcmp(config.download_dir, "~"))
            return g_strdup(g_get_home_dir());
        if (g_str_has_prefix(config.download_dir, "~/"))
            return g_build_filename(g_get_home_dir(), config.download_dir + 2, NULL);
        return g_strdup(config.download_dir);
    }
    const char *d = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
    return d ? g_strdup(d) : g_build_filename(g_get_home_dir(), "Downloads", NULL);
}

static char *safe_download_filename(const char *suggested)
{
    char *base = g_path_get_basename(suggested && *suggested ? suggested : "download");
    char *valid = g_utf8_make_valid(base, -1);
    g_free(base);
    if (!*valid || !strcmp(valid, ".") || !strcmp(valid, "..")) {
        g_free(valid);
        return g_strdup("download");
    }
    return valid;
}

static char *tui_progress_bar(double fraction, guint width)
{
    fraction = CLAMP(fraction, 0.0, 1.0);
    guint filled = (guint)(fraction * width + 0.5);
    GString *bar = g_string_new("[");
    for (guint i = 0; i < width; i++)
        g_string_append_c(bar, i < filled ? '#' : '.');
    g_string_append_c(bar, ']');
    return g_string_free(bar, FALSE);
}

static double download_fraction(DownloadInfo *info)
{
    if (info->total > 0)
        return CLAMP((double)info->received / (double)info->total, 0.0, 1.0);
    return CLAMP(webkit_download_get_estimated_progress(info->download), 0.0, 1.0);
}

static void progress_render(void)
{
    if (!progress_label) return;

    GString *label = g_string_new(NULL);
    guint downloads_count = 0;
    double downloads_sum = 0.0;
    DownloadInfo *latest = NULL;
    for (guint i = 0; active_downloads && i < active_downloads->len; i++) {
        DownloadInfo *info = g_ptr_array_index(active_downloads, i);
        if (info->failed) continue;
        downloads_sum += download_fraction(info);
        downloads_count++;
        latest = info;
    }
    if (downloads_count) {
        double fraction = downloads_sum / downloads_count;
        char *bar = tui_progress_bar(fraction, 12);
        g_string_append_printf(label, "DL %s %3.0f%%", bar, fraction * 100.0);
        if (downloads_count > 1)
            g_string_append_printf(label, " (%u files)", downloads_count);
        else if (latest && latest->filename && *latest->filename)
            g_string_append_printf(label, "  %s", latest->filename);
        g_free(bar);
    }

    /* Show both transfers when a page navigation and a download overlap. */
    if (page_loading) {
        char *bar = tui_progress_bar(page_progress, 12);
        if (label->len) g_string_append(label, "  ");
        g_string_append_printf(label, "LOAD %s %3.0f%%", bar, page_progress * 100.0);
        g_free(bar);
    }

    gtk_label_set_text(GTK_LABEL(progress_label), label->str);
    g_string_free(label, TRUE);
}

void browser_set_page_progress(double progress, gboolean loading)
{
    page_progress = CLAMP(progress, 0.0, 1.0);
    page_loading = loading;
    progress_render();
}

static gboolean clear_message(gpointer data)
{
    message_timer = 0;
    if (status) gtk_label_set_text(GTK_LABEL(status), "");
    return G_SOURCE_REMOVE;
}

/* Messages fade after a few seconds, like qutebrowser's. */
static void status_message(const char *message)
{
    if (!status) return;
    if (message_timer) g_source_remove(message_timer);
    message_timer = 0;
    gtk_label_set_text(GTK_LABEL(status), message ? message : "");
    if (message && *message) message_timer = g_timeout_add_seconds(6, clear_message, NULL);
}

void browser_message(const char *text)
{
    status_message(text);
}

void browser_link_hover(const char *uri)
{
    if (!status) return;
    if (message_timer) g_source_remove(message_timer);
    message_timer = 0;
    gtk_label_set_text(GTK_LABEL(status), uri ? uri : "");
}

static char *unique_download_path(const char *dir, const char *suggested)
{
    char *base = safe_download_filename(suggested);
    char *path = g_build_filename(dir, base, NULL);
    for (guint n = 1; g_file_test(path, G_FILE_TEST_EXISTS) && n < 10000; n++) {
        char *dot = strrchr(base, '.');
        char *stem = dot && dot != base ? g_strndup(base, (gsize)(dot - base)) : g_strdup(base);
        char *name = g_strdup_printf("%s (%u)%s", stem, n, dot && dot != base ? dot : "");
        g_free(path);
        path = g_build_filename(dir, name, NULL);
        g_free(stem);
        g_free(name);
    }
    g_free(base);
    if (g_file_test(path, G_FILE_TEST_EXISTS)) {
        g_free(path);
        return NULL;
    }
    return path;
}

static char *choose_download_file(const char *suggested, gboolean *allow_overwrite)
{
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Save download", GTK_WINDOW(win), GTK_FILE_CHOOSER_ACTION_SAVE,
        "Cancel", GTK_RESPONSE_CANCEL,
        "Save", GTK_RESPONSE_ACCEPT,
        NULL);
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog), TRUE);

    char *raw_dir = download_dir();
    char *initial_dir = g_canonicalize_filename(raw_dir, NULL);
    g_free(raw_dir);
    if (!g_file_test(initial_dir, G_FILE_TEST_IS_DIR)) {
        g_free(initial_dir);
        const char *fallback = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
        initial_dir = g_strdup(fallback ? fallback : g_get_home_dir());
    }
    (void)gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), initial_dir);
    g_free(initial_dir);

    char *base = safe_download_filename(suggested);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), base);
    g_free(base);

    char *chosen = NULL;
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        chosen = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (chosen) {
            char *canonical = g_canonicalize_filename(chosen, NULL);
            g_free(chosen);
            chosen = canonical;
            if (allow_overwrite) *allow_overwrite = TRUE; /* the GTK chooser already confirmed replacement */
        }
    }
    gtk_widget_destroy(dialog);
    return chosen;
}

static gboolean on_decide_destination(WebKitDownload *dl, const char *suggested, gpointer u)
{
    GError *error = NULL;
    char *absolute_path = NULL;
    gboolean allow_overwrite = FALSE;

    if (config.always_use_download_dir) {
        char *raw_dir = download_dir();
        char *dir = g_canonicalize_filename(raw_dir, NULL);
        g_free(raw_dir);

        if (g_mkdir_with_parents(dir, 0755) != 0 ||
            !g_file_test(dir, G_FILE_TEST_IS_DIR) || g_access(dir, W_OK | X_OK) != 0) {
            int saved_errno = errno;
            char *message = g_strdup_printf("DOWNLOAD ERROR: cannot use folder '%s' (%s)",
                                            dir, g_strerror(saved_errno));
            status_message(message);
            g_printerr("monivo: download directory '%s' is unavailable: %s\n",
                       dir, g_strerror(saved_errno));
            g_free(message);
            webkit_download_cancel(dl);
            g_free(dir);
            return TRUE;
        }
        absolute_path = unique_download_path(dir, suggested);
        g_free(dir);
        if (!absolute_path) {
            status_message("DOWNLOAD ERROR: too many files with the same name");
            webkit_download_cancel(dl);
            return TRUE;
        }
    } else {
        absolute_path = choose_download_file(suggested, &allow_overwrite);
        if (!absolute_path) {
            status_message("DOWNLOAD CANCELLED");
            webkit_download_cancel(dl);
            return TRUE;
        }
    }

    char *parent = g_path_get_dirname(absolute_path);
    if (!g_file_test(parent, G_FILE_TEST_IS_DIR) || g_access(parent, W_OK | X_OK) != 0) {
        int saved_errno = errno;
        char *message = g_strdup_printf("DOWNLOAD ERROR: folder is not writable (%s)",
                                        g_strerror(saved_errno));
        status_message(message);
        g_printerr("monivo: cannot write to '%s': %s\n", parent, g_strerror(saved_errno));
        g_free(message);
        webkit_download_cancel(dl);
        g_free(parent);
        g_free(absolute_path);
        return TRUE;
    }
    g_free(parent);

    char *uri = g_filename_to_uri(absolute_path, NULL, &error);
    if (!uri) {
        char *msg = g_strdup_printf("DOWNLOAD ERROR: cannot set destination (%s)",
                                    error ? error->message : "invalid file path");
        status_message(msg);
        g_free(msg);
        g_clear_error(&error);
        webkit_download_cancel(dl);
        g_free(absolute_path);
        return TRUE;
    }

    webkit_download_set_allow_overwrite(dl, allow_overwrite);
    webkit_download_set_destination(dl, uri);
    DownloadInfo *info = download_info_find(dl);
    if (info) {
        WebKitURIResponse *response = webkit_download_get_response(dl);
        if (response)
            info->total = webkit_uri_response_get_content_length(response);
        info->received = webkit_download_get_received_data_length(dl);
        g_free(info->path);
        info->path = g_strdup(absolute_path);
        g_free(info->filename);
        info->filename = g_path_get_basename(absolute_path);
    }
    g_free(uri);
    g_free(absolute_path);
    progress_render();
    return TRUE;
}

static void on_dl_progress(WebKitDownload *dl, GParamSpec *p, gpointer u)
{
    DownloadInfo *info = download_info_find(dl);
    if (!info) return;
    WebKitURIResponse *response = webkit_download_get_response(dl);
    if (response)
        info->total = webkit_uri_response_get_content_length(response);
    progress_render();
}

static void on_dl_received(WebKitDownload *dl, guint64 length, gpointer u)
{
    DownloadInfo *info = download_info_find(dl);
    if (!info) return;
    info->received += length;
    progress_render();
}

static void on_dl_created_destination(WebKitDownload *dl, const char *destination, gpointer u)
{
    DownloadInfo *info = download_info_find(dl);
    if (!info || !destination) return;
    char *path = g_filename_from_uri(destination, NULL, NULL);
    if (path) {
        g_free(info->path);
        info->path = path;
        g_free(info->filename);
        info->filename = g_path_get_basename(path);
        progress_render();
    }
}

static void download_remove(WebKitDownload *dl)
{
    for (guint i = 0; active_downloads && i < active_downloads->len; i++) {
        DownloadInfo *info = g_ptr_array_index(active_downloads, i);
        if (info->download == dl) {
            g_ptr_array_remove_index(active_downloads, i);
            break;
        }
    }
    progress_render();
}

static void on_dl_finished(WebKitDownload *dl, gpointer u)
{
    DownloadInfo *info = download_info_find(dl);
    if (info && !info->failed) {
        char *message = g_strdup_printf("SAVED  %s",
                                        info->filename ? info->filename : "download");
        status_message(message);
        g_free(message);
    }
    /* WebKit emits finished after failed; keep failure state until this point. */
    download_remove(dl);
}

static void on_dl_failed(WebKitDownload *dl, GError *error, gpointer u)
{
    DownloadInfo *info = download_info_find(dl);
    const char *name = info && info->filename ? info->filename : "download";
    if (info) info->failed = TRUE;
    gboolean cancelled = error && g_error_matches(error, WEBKIT_DOWNLOAD_ERROR,
                                                   WEBKIT_DOWNLOAD_ERROR_CANCELLED_BY_USER);
    char *message = cancelled
        ? g_strdup_printf("DOWNLOAD CANCELLED  %s", name)
        : g_strdup_printf("DOWNLOAD FAILED  %s: %s", name,
                           error && error->message ? error->message : "transfer error");
    status_message(message);
    g_free(message);
    /* Do not remove the record here: WebKit emits ::finished after ::failed. */
    progress_render();
}

static void on_download_started(WebKitWebContext *c, WebKitDownload *dl, gpointer u)
{
    if (!active_downloads)
        active_downloads = g_ptr_array_new_with_free_func(download_info_free);

    DownloadInfo *info = g_new0(DownloadInfo, 1);
    info->download = g_object_ref(dl);
    WebKitURIResponse *response = webkit_download_get_response(dl);
    if (response) info->total = webkit_uri_response_get_content_length(response);
    WebKitURIRequest *request = webkit_download_get_request(dl);
    const char *uri = request ? webkit_uri_request_get_uri(request) : NULL;
    if (uri) {
        char *basename = g_path_get_basename(uri);
        info->filename = g_uri_unescape_string(basename, NULL);
        if (!info->filename) info->filename = g_strdup(basename);
        g_free(basename);
    }
    if (!info->filename) info->filename = g_strdup("download");
    info->received = webkit_download_get_received_data_length(dl);
    g_ptr_array_add(active_downloads, info);

    g_signal_connect(dl, "decide-destination", G_CALLBACK(on_decide_destination), NULL);
    g_signal_connect(dl, "notify::estimated-progress", G_CALLBACK(on_dl_progress), NULL);
    g_signal_connect(dl, "notify::response", G_CALLBACK(on_dl_progress), NULL);
    g_signal_connect(dl, "received-data", G_CALLBACK(on_dl_received), NULL);
    g_signal_connect(dl, "created-destination", G_CALLBACK(on_dl_created_destination), NULL);
    g_signal_connect(dl, "finished", G_CALLBACK(on_dl_finished), NULL);
    g_signal_connect(dl, "failed", G_CALLBACK(on_dl_failed), NULL);
    progress_render();
}

/* ---------- content filters: NoScript modes + runtime ABP subset ---------- */

typedef void (*FilterReadyFunc)(WebKitUserContentFilter *filter, gpointer data);
typedef struct {
    char *identifier;
    GBytes *bytes;
    FilterReadyFunc ready;
    gpointer data;
} FilterTask;

static void report_error(const char *what, GError *error)
{
    g_printerr("monivo: %s: %s\n", what, error ? error->message : "failed");
    status_message(what);
    g_clear_error(&error);
}

static void filter_task_free(FilterTask *task)
{
    if (!task) return;
    g_free(task->identifier);
    if (task->bytes) g_bytes_unref(task->bytes);
    g_free(task);
}

static void on_filter_saved(GObject *object, GAsyncResult *result, gpointer user_data)
{
    FilterTask *task = user_data;
    GError *error = NULL;
    WebKitUserContentFilter *filter = webkit_user_content_filter_store_save_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(object), result, &error);
    if (!filter) report_error("content filter compile failed", error);
    task->ready(filter, task->data);
    filter_task_free(task);
}

static void on_filter_loaded(GObject *object, GAsyncResult *result, gpointer user_data)
{
    FilterTask *task = user_data;
    GError *error = NULL;
    WebKitUserContentFilter *filter = webkit_user_content_filter_store_load_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(object), result, &error);
    if (filter) {
        task->ready(filter, task->data);
        filter_task_free(task);
        return;
    }
    g_clear_error(&error);
    webkit_user_content_filter_store_save(filter_store, task->identifier, task->bytes,
        NULL, on_filter_saved, task);
}

static void load_or_compile_filter(const char *identifier, const char *json,
                                   FilterReadyFunc ready, gpointer data)
{
    FilterTask *task = g_new0(FilterTask, 1);
    task->identifier = g_strdup(identifier);
    task->bytes = g_bytes_new(json, strlen(json));
    task->ready = ready;
    task->data = data;
    webkit_user_content_filter_store_load(filter_store, identifier, NULL, on_filter_loaded, task);
}

static char *noscript_json(int mode)
{
    if (mode == 0) {
        return g_strdup("[{\"trigger\":{\"url-filter\":\".*\",\"resource-type\":[\"font\"]},\"action\":{\"type\":\"block\"}}]");
    }
    return g_strdup(
        "[{\"trigger\":{\"url-filter\":\".*\",\"resource-type\":[\"script\",\"media\",\"raw\",\"font\"]},\"action\":{\"type\":\"block\"}},"
        "{\"trigger\":{\"url-filter\":\".*\",\"resource-type\":[\"document\"],\"load-context\":[\"child-frame\"]},\"action\":{\"type\":\"block\"}}]");
}

static void append_json_string(GString *out, const char *value)
{
    g_string_append_c(out, '"');
    for (const guchar *p = (const guchar *)(value ? value : ""); *p; p++) {
        switch (*p) {
        case '"': g_string_append(out, "\\\""); break;
        case '\\': g_string_append(out, "\\\\"); break;
        case '\n': g_string_append(out, "\\n"); break;
        case '\r': g_string_append(out, "\\r"); break;
        case '\t': g_string_append(out, "\\t"); break;
        default:
            if (*p < 0x20) g_string_append_printf(out, "\\u%04x", *p);
            else g_string_append_c(out, (char)*p);
        }
    }
    g_string_append_c(out, '"');
}

static gboolean regex_char_needs_escape(char c)
{
    return strchr(".\\+?()[]{}|$", c) != NULL;
}

static char *abp_to_regex(const char *pattern)
{
    GString *regex = g_string_new(NULL);
    const char *p = pattern;
    gboolean host_anchor = g_str_has_prefix(p, "||");
    gboolean left_anchor = !host_anchor && *p == '|';
    if (host_anchor) {
        p += 2;
        g_string_append(regex, "^[^:]+://+([^/]+\\.)?");
    } else if (left_anchor) {
        p++;
        g_string_append_c(regex, '^');
    }
    gboolean right_anchor = FALSE;
    size_t length = strlen(p);
    if (length && p[length - 1] == '|') {
        right_anchor = TRUE;
        length--;
    }
    for (size_t i = 0; i < length; i++) {
        char c = p[i];
        if (c == '*') g_string_append(regex, ".*");
        else if (c == '^') g_string_append(regex, "[/:?&=;,]");
        else {
            if (regex_char_needs_escape(c)) g_string_append_c(regex, '\\');
            g_string_append_c(regex, c);
        }
    }
    if (right_anchor) g_string_append_c(regex, '$');
    return g_string_free(regex, FALSE);
}

static gboolean selector_is_simple(const char *selector)
{
    if (!selector || !*selector || strlen(selector) > 500) return FALSE;
    for (const char *p = selector; *p; p++) {
        if (!(g_ascii_isalnum(*p) || strchr(" _-#.>+~,*[]=:()'\"", *p))) return FALSE;
    }
    return TRUE;
}

static void append_filter_rule(GString *rules, const char *regex, gboolean allow,
                               char **types, guint type_count, const char *load_type,
                               gboolean *first)
{
    if (!*first) g_string_append_c(rules, ',');
    *first = FALSE;
    g_string_append(rules, "{\"trigger\":{\"url-filter\":");
    append_json_string(rules, regex);
    if (type_count) {
        g_string_append(rules, ",\"resource-type\":[");
        for (guint i = 0; i < type_count; i++) {
            if (i) g_string_append_c(rules, ',');
            append_json_string(rules, types[i]);
        }
        g_string_append_c(rules, ']');
    }
    if (load_type) {
        g_string_append(rules, ",\"load-type\":[");
        append_json_string(rules, load_type);
        g_string_append_c(rules, ']');
    }
    g_string_append(rules, "},\"action\":{\"type\":");
    append_json_string(rules, allow ? "ignore-previous-rules" : "block");
    g_string_append(rules, "}}");
}

static char *build_adblock_json(void)
{
    if (!config.adblock_list || !*config.adblock_list) {
        g_printerr("monivo: no adblock filter paths are configured\n");
        return g_strdup("[]");
    }

    /* The old Lua configuration accepted several adblock_lists. Keep that
       behavior in the runtime settings: one path per line, deduplicated below. */
    char **paths = g_strsplit(config.adblock_list, "\n", -1);
    GString *merged = g_string_new(NULL);
    guint loaded_files = 0;
    for (int i = 0; paths[i]; i++) {
        char *path = g_strstrip(paths[i]);
        if (!*path || *path == '#') continue;
        char *part = NULL;
        GError *read_error = NULL;
        if (!g_file_get_contents(path, &part, NULL, &read_error)) {
            g_printerr("monivo: cannot read filter list '%s': %s\n", path,
                       read_error ? read_error->message : "read failed");
            g_clear_error(&read_error);
            continue;
        }
        g_string_append(merged, part);
        if (merged->len && merged->str[merged->len - 1] != '\n')
            g_string_append_c(merged, '\n');
        loaded_files++;
        g_free(part);
    }
    g_strfreev(paths);
    if (!loaded_files) {
        g_string_free(merged, TRUE);
        g_printerr("monivo: none of the configured adblock lists could be read\n");
        return g_strdup("[]");
    }
    char *contents = g_string_free(merged, FALSE);

    GString *blocks = g_string_new("[");
    GString *cosmetics = g_string_new(NULL);
    GString *allows = g_string_new(NULL);
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    gboolean first_block = TRUE, first_css = TRUE, first_allow = TRUE;
    guint accepted = 0;
    char **lines = g_strsplit(contents, "\n", -1);

    for (int i = 0; lines[i] && accepted < 150000; i++) {
        char *line = g_strstrip(lines[i]);
        if (!*line || *line == '!' || *line == '[') continue;
        gboolean allow = g_str_has_prefix(line, "@@");
        if (allow) line += 2;

        char *cosmetic = strstr(line, "##");
        if (cosmetic) {
            *cosmetic = '\0';
            const char *selector = cosmetic + 2;
            if (!*line && selector_is_simple(selector)) {
                char *key = g_strdup_printf("css:%s", selector);
                if (!g_hash_table_contains(seen, key)) {
                    g_hash_table_add(seen, key);
                    if (!first_css) g_string_append_c(cosmetics, ',');
                    first_css = FALSE;
                    g_string_append(cosmetics, "{\"trigger\":{\"url-filter\":\".*\"},\"action\":{\"type\":\"css-display-none\",\"selector\":");
                    append_json_string(cosmetics, selector);
                    g_string_append(cosmetics, "}}");
                    accepted++;
                } else g_free(key);
            }
            continue;
        }

        char *pattern = g_strdup(line);
        char *options = strchr(pattern, '$');
        if (options) *options++ = '\0';
        if (!*pattern || strlen(pattern) > 512) { g_free(pattern); continue; }

        char *types_store[12];
        guint type_count = 0;
        const char *load_type = NULL;
        gboolean bad_option = FALSE;
        if (options) {
            char **opts = g_strsplit(options, ",", -1);
            for (int j = 0; opts[j]; j++) {
                char *opt = g_strstrip(opts[j]);
                gboolean negated = *opt == '~';
                if (negated) opt++;
                if (!strcmp(opt, "third-party") || !strcmp(opt, "3p")) {
                    if (negated) bad_option = TRUE;
                    else load_type = "third-party";
                } else if (!strcmp(opt, "first-party") || !strcmp(opt, "1p")) {
                    if (negated) load_type = "third-party";
                    else load_type = "first-party";
                } else if (!strcmp(opt, "important") || !strcmp(opt, "match-case")) {
                    /* Accepted syntax; WebKit content rules don't expose a direct equivalent. */
                } else if (!negated && (!strcmp(opt, "script") || !strcmp(opt, "image") ||
                           !strcmp(opt, "stylesheet") || !strcmp(opt, "font") ||
                           !strcmp(opt, "media") || !strcmp(opt, "xmlhttprequest") ||
                           !strcmp(opt, "xhr"))) {
                    if (type_count >= G_N_ELEMENTS(types_store)) {
                        bad_option = TRUE;
                    } else {
                        const char *mapped = !strcmp(opt, "stylesheet") ? "style-sheet" :
                                             (!strcmp(opt, "xmlhttprequest") || !strcmp(opt, "xhr")) ? "raw" : opt;
                        types_store[type_count++] = g_strdup(mapped);
                    }
                } else {
                    bad_option = TRUE;
                }
            }
            g_strfreev(opts);
        }
        if (bad_option) {
            for (guint j = 0; j < type_count; j++) g_free(types_store[j]);
            g_free(pattern);
            continue;
        }

        gboolean host_pattern = g_str_has_prefix(pattern, "||");
        if (!type_count) {
            const char *defaults[] = { "image", "style-sheet", "script", "font", "raw", "svg-document", "media" };
            for (guint j = 0; j < G_N_ELEMENTS(defaults); j++) types_store[type_count++] = g_strdup(defaults[j]);
            if (host_pattern) types_store[type_count++] = g_strdup("document");
        }
        char *regex = abp_to_regex(pattern);
        char *key = g_strdup_printf("%d:%s:%s", allow, regex, load_type ? load_type : "");
        if (!g_hash_table_contains(seen, key)) {
            g_hash_table_add(seen, key);
            GString *destination = allow ? allows : blocks;
            gboolean *first = allow ? &first_allow : &first_block;
            append_filter_rule(destination, regex, allow, types_store, type_count, load_type, first);
            accepted++;
        } else g_free(key);
        for (guint j = 0; j < type_count; j++) g_free(types_store[j]);
        g_free(regex);
        g_free(pattern);
    }

    g_strfreev(lines);
    g_free(contents);
    g_hash_table_unref(seen);

    GString *result = g_string_new("[");
    gboolean comma = FALSE;
    if (!first_block) {
        g_string_append_len(result, blocks->str + 1, blocks->len - 1);
        comma = TRUE;
    }
    if (!first_css) {
        if (comma) g_string_append_c(result, ',');
        g_string_append(result, cosmetics->str);
        comma = TRUE;
    }
    if (!first_allow) {
        if (comma) g_string_append_c(result, ',');
        g_string_append(result, allows->str);
    }
    g_string_append_c(result, ']');
    g_string_free(blocks, TRUE);
    g_string_free(cosmetics, TRUE);
    g_string_free(allows, TRUE);
    return g_string_free(result, FALSE);
}

static void apply_filter_state(void)
{
    if (!ucm) return;
    if (ns_added) {
        webkit_user_content_manager_remove_filter(ucm, ns_added);
        ns_added = NULL;
    }
    if (config.noscript_enabled && ns_filter[config.noscript_mode]) {
        ns_added = ns_filter[config.noscript_mode];
        webkit_user_content_manager_add_filter(ucm, ns_added);
    }
    if (adblock_added && adblock_filter) {
        webkit_user_content_manager_remove_filter(ucm, adblock_filter);
        adblock_added = FALSE;
    }
    if (config.adblock_enabled && adblock_filter) {
        webkit_user_content_manager_add_filter(ucm, adblock_filter);
        adblock_added = TRUE;
    }
}

static void startup_filter_done(void)
{
    if (--startup_pending > 0) return;
    apply_filter_state();
    tabs_filters_ready(start_uri);
    g_clear_pointer(&start_uri, g_free);
}

static void on_initial_ns_ready(WebKitUserContentFilter *filter, gpointer data)
{
    int slot = GPOINTER_TO_INT(data);
    ns_filter[slot] = filter;
    startup_filter_done();
}

static void on_initial_adblock_ready(WebKitUserContentFilter *filter, gpointer data)
{
    adblock_filter = filter;
    adblock_id = g_strdup((const char *)data);
    g_free(data);
    startup_filter_done();
}

static void on_applied_adblock_ready(WebKitUserContentFilter *filter, gpointer data)
{
    char *new_id = data;
    if (!filter) {                 /* compile failed: keep the list that already works */
        g_free(new_id);
        reload_after_adblock = FALSE;
        return;
    }
    if (adblock_added && adblock_filter) {
        webkit_user_content_manager_remove_filter(ucm, adblock_filter);
        adblock_added = FALSE;
    }
    if (adblock_filter) g_object_unref(adblock_filter);
    adblock_filter = filter;
    g_free(adblock_id);
    adblock_id = g_strdup(new_id);
    g_free(new_id);
    apply_filter_state();
    if (reload_after_adblock) tabs_reload_all();
    reload_after_adblock = FALSE;
}

static void setup_filters(void)
{
    char *dir = g_build_filename(g_get_user_cache_dir(), "monivo", "filters", NULL);
    g_mkdir_with_parents(dir, 0700);
    filter_store = webkit_user_content_filter_store_new(dir);
    g_free(dir);

    startup_pending = 2 + (config.adblock_enabled ? 1 : 0);
    for (int i = 0; i < 2; i++) {
        char *json = noscript_json(i);
        char *id = g_strdup_printf("noscript-%d-v1", i + 1);
        load_or_compile_filter(id, json, on_initial_ns_ready, GINT_TO_POINTER(i));
        g_free(id);
        g_free(json);
    }
    if (config.adblock_enabled) {
        char *json = build_adblock_json();
        char *checksum = g_compute_checksum_for_string(G_CHECKSUM_SHA256, json, -1);
        char *id = g_strdup_printf("ab-%s", checksum);
        load_or_compile_filter(id, json, on_initial_adblock_ready, g_strdup(id));
        g_free(checksum);
        g_free(id);
        g_free(json);
    }
}

/* ---------- themes and runtime configuration ---------- */

typedef struct {
    const char *bg;     /* dialogs, window            */
    const char *bar;    /* tab bar + status bar       */
    const char *sel;    /* selected tab               */
    const char *fg;
    const char *dim;    /* unselected tabs, [x/y]     */
} Palette;

static void apply_css(void)
{
    /* One static stylesheet; the theme only changes the five palette colours. */
    static const char *css =
        "window,dialog{background-color:@mv_bg;color:@mv_fg;}"
        ".tabbar,.tabbar scrolledwindow,.tabbar viewport{background-color:@mv_bar;border:0;padding:0;}"
        ".tab{background-color:@mv_bar;color:@mv_dim;font-size:9pt;}"
        ".tab-active{background-color:@mv_sel;color:@mv_fg;}"
        ".tab-ind{min-width:3px;margin-right:6px;}"
        ".ind-load{background-color:#3b6fd8;}"
        ".ind-done{background-color:#00c800;}"
        ".ind-error{background-color:#e03030;}"
        ".statusbar{background-color:@mv_bar;color:@mv_fg;font-family:monospace;font-size:9pt;padding:1px 0;}"
        ".statusbar label{padding:0 6px;}"
        ".url-secure{color:#00c800;}"
        ".url-insecure{color:#e06060;}"
        ".status-dim{color:@mv_dim;}"
        ".statusbar entry{background:none;background-color:transparent;border:0;border-image:none;"
        "box-shadow:none;padding:0;min-height:0;color:@mv_fg;}"
        ".dim-label{opacity:.72;font-size:10px;}";
    static const Palette gtk_theme = {
        "@theme_bg_color", "@theme_bg_color", "mix(@theme_bg_color,@theme_fg_color,0.14)",
        "@theme_fg_color", "mix(@theme_fg_color,@theme_bg_color,0.4)" };
    static const Palette palettes[] = {
        [MONIVO_THEME_QT]     = { "#eceff3", "#e2e6eb", "#cfd8e2", "#20242a", "#5a6470" },
        [MONIVO_THEME_DARK]   = { "#202124", "#000000", "#333333", "#ffffff", "#9a9a9a" },
        [MONIVO_THEME_AMOLED] = { "#000000", "#000000", "#1e1e1e", "#f5f5f5", "#808080" },
        [MONIVO_THEME_LIGHT]  = { "#f7f7f8", "#ececee", "#ffffff", "#202124", "#6a6a6a" },
    };

    GtkSettings *settings = gtk_settings_get_default();
    if (!system_theme_captured) {
        g_object_get(settings, "gtk-application-prefer-dark-theme", &system_prefer_dark, NULL);
        system_theme_captured = TRUE;
    }
    gboolean prefer_dark = system_prefer_dark;
    const Palette *palette = &gtk_theme;
    switch (config.theme) {
    case MONIVO_THEME_QT:
    case MONIVO_THEME_LIGHT:
        palette = &palettes[config.theme];
        prefer_dark = FALSE;
        break;
    case MONIVO_THEME_DARK:
    case MONIVO_THEME_AMOLED:
        palette = &palettes[config.theme];
        prefer_dark = TRUE;
        break;
    case MONIVO_THEME_GTK:
    default:
        break;
    }

    if (active_css) {
        gtk_style_context_remove_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(active_css));
        g_object_unref(active_css);
    }
    active_css = gtk_css_provider_new();
    char *full_css = g_strdup_printf(
        "@define-color mv_bg %s;@define-color mv_bar %s;@define-color mv_sel %s;"
        "@define-color mv_fg %s;@define-color mv_dim %s;%s",
        palette->bg, palette->bar, palette->sel, palette->fg, palette->dim, css);
    gtk_css_provider_load_from_data(active_css, full_css, -1, NULL);
    g_free(full_css);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(active_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_set(settings, "gtk-application-prefer-dark-theme", prefer_dark, NULL);
}

/* ---------- user scripts + scroll position ---------- */

/* Runs in an isolated world so pages cannot see or forge it. It only pings the
   browser when the document scrolls or resizes; the browser then asks for the
   position of the *active* tab, so background tabs cannot confuse the display. */
static const char *scroll_ping_js =
    "(function(){var p=0;function f(){if(p)return;p=1;requestAnimationFrame(function(){p=0;"
    "try{webkit.messageHandlers.monivo_scroll.postMessage(0);}catch(e){}});}"
    "addEventListener('scroll',f,{passive:true});addEventListener('resize',f,{passive:true});})();";

static const char *scroll_query_js =
    "(function(){var e=document.scrollingElement||document.documentElement;"
    "var m=e.scrollHeight-e.clientHeight;return m<=0?-1:Math.round(e.scrollTop*100/m);})()";

static void on_scroll_result(GObject *source, GAsyncResult *result, gpointer data)
{
    GError *error = NULL;
    WebKitJavascriptResult *js = webkit_web_view_run_javascript_finish(
        WEBKIT_WEB_VIEW(source), result, &error);
    g_clear_error(&error);
    if (WEBKIT_WEB_VIEW(source) != view || !scroll_label) {
        if (js) webkit_javascript_result_unref(js);
        return;
    }
    char text[16] = "[--]";          /* scripts are off (NoScript Strict) or the page is not ready */
    if (js) {
        JSCValue *value = webkit_javascript_result_get_js_value(js);
        if (jsc_value_is_number(value)) {
            int percent = (int)jsc_value_to_double(value);
            if (percent < 0)          g_strlcpy(text, "[all]", sizeof text);
            else if (percent == 0)    g_strlcpy(text, "[top]", sizeof text);
            else if (percent >= 100)  g_strlcpy(text, "[bot]", sizeof text);
            else                      g_snprintf(text, sizeof text, "[%d%%]", percent);
        }
        webkit_javascript_result_unref(js);
    }
    gtk_label_set_text(GTK_LABEL(scroll_label), text);
}

static gboolean scroll_query_fire(gpointer data)
{
    scroll_timer = 0;
    if (view)
        webkit_web_view_run_javascript_in_world(view, scroll_query_js, "monivo", NULL,
                                                on_scroll_result, NULL);
    return G_SOURCE_REMOVE;
}

static void scroll_query_soon(void)
{
    if (!scroll_timer) scroll_timer = g_timeout_add(60, scroll_query_fire, NULL);
}

static void on_scroll_message(WebKitUserContentManager *manager, WebKitJavascriptResult *js, gpointer data)
{
    scroll_query_soon();
}

void browser_status_refresh(void)
{
    if (!url_label || !view) return;

    const char *uri = webkit_web_view_get_uri(view);
    gboolean show = uri && *uri && strcmp(uri, HOME_URI) != 0;
    GtkStyleContext *style = gtk_widget_get_style_context(url_label);
    gtk_style_context_remove_class(style, "url-secure");
    gtk_style_context_remove_class(style, "url-insecure");
    if (show && g_str_has_prefix(uri, "https://")) gtk_style_context_add_class(style, "url-secure");
    else if (show && g_str_has_prefix(uri, "http://")) gtk_style_context_add_class(style, "url-insecure");
    gtk_label_set_text(GTK_LABEL(url_label), show ? uri : "");

    guint index = 1, count = 1;
    tabs_get_position(&index, &count);
    char *position = g_strdup_printf("[%u/%u]", index, count);
    gtk_label_set_text(GTK_LABEL(tabpos_label), position);
    g_free(position);

    scroll_query_soon();
}

static void update_user_scripts(void)
{
    if (!ucm) return;
    webkit_user_content_manager_remove_all_scripts(ucm);

    WebKitUserScript *ping = webkit_user_script_new_for_world(scroll_ping_js,
        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
        "monivo", NULL, NULL);
    webkit_user_content_manager_add_script(ucm, ping);
    webkit_user_script_unref(ping);

    if (config.canvas_mode == 0) return;
    char *source = load_asset("canvas.js");
    if (!source) return;
    char *script = g_strdup_printf("%s\n(%u,%d);", source, g_random_int(), config.canvas_mode);
    WebKitUserScript *user_script = webkit_user_script_new(script,
        WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
        WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, NULL, NULL);
    webkit_user_content_manager_add_script(ucm, user_script);
    webkit_user_script_unref(user_script);
    g_free(script);
    g_free(source);
}

void browser_apply_config(gboolean reload)
{
    if (config.timezone && *config.timezone) {
        g_setenv("TZ", config.timezone, TRUE);
        tzset();
    } else {
        g_unsetenv("TZ");
        tzset();
    }

    if (ctx) set_preferred_languages(config.languages);
    apply_css();
    update_user_scripts();
    if (win) gtk_window_resize(GTK_WINDOW(win), config.window_width, config.window_height);
    tabs_apply_settings();

    gboolean waiting_for_adblock = FALSE;
    if (config.adblock_enabled) {
        char *json = build_adblock_json();
        char *checksum = g_compute_checksum_for_string(G_CHECKSUM_SHA256, json, -1);
        char *id = g_strdup_printf("ab-%s", checksum);
        if (!adblock_filter || g_strcmp0(id, adblock_id) != 0) {
            reload_after_adblock = reload;
            load_or_compile_filter(id, json, on_applied_adblock_ready, g_strdup(id));
            waiting_for_adblock = TRUE;
        }
        g_free(id);
        g_free(checksum);
        g_free(json);
    }
    apply_filter_state();
    if (reload && !waiting_for_adblock) tabs_reload_all();
    if (g_strcmp0(config.timezone, initial_timezone) != 0)
        status_message("Timezone saved; restart Monivo for WebKit to pick it up.");
}

/* ---------- command line, status bar and UI ---------- */

/* The command prompt takes over the left side of the status bar, as in qutebrowser. */
static void hide_command_prompt(void)
{
    if (command_box) gtk_widget_hide(command_box);
    if (status) gtk_widget_show(status);
    if (view) gtk_widget_grab_focus(GTK_WIDGET(view));
}

void browser_command_prompt_open(void)
{
    if (!command_box || !command_entry) return;
    gtk_entry_set_text(GTK_ENTRY(command_entry), "");
    gtk_widget_hide(status);
    gtk_widget_show(command_box);
    gtk_widget_grab_focus(command_entry);
}

static void disown_process(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = SIG_IGN;
    sigemptyset(&action.sa_mask);
    (void)sigaction(SIGHUP, &action, NULL);
#ifdef SIGPIPE
    (void)sigaction(SIGPIPE, &action, NULL);
#endif
    int null_fd = open("/dev/null", O_RDWR);
    if (null_fd >= 0) {
        (void)dup2(null_fd, STDIN_FILENO);
        (void)dup2(null_fd, STDOUT_FILENO);
        (void)dup2(null_fd, STDERR_FILENO);
        if (null_fd > STDERR_FILENO) close(null_fd);
    }
    /* setsid succeeds when the app was not started as its process-group leader. */
    (void)setsid();
}

static void execute_command(const char *input)
{
    char *line = g_strdup(input ? input : "");
    g_strstrip(line);
    if (*line == ':') memmove(line, line + 1, strlen(line));
    char *args = line;
    while (*args && !g_ascii_isspace(*args)) args++;
    if (*args) *args++ = '\0';
    while (g_ascii_isspace(*args)) args++;

    if (!*line) {
        g_free(line);
        hide_command_prompt();
        return;
    }

    if (!strcmp(line, "open") || !strcmp(line, "o")) {
        char *uri = resolve_input(*args ? args : "monivo:about");
        if (uri) {
            webkit_web_view_load_uri(view, uri);
            g_free(uri);
        } else status_message("open: invalid URL or empty query");
    } else if (!strcmp(line, "tab-open") || !strcmp(line, "topen")) {
        tabs_add(TRUE, FALSE);
        char *uri = resolve_input(*args ? args : "monivo:about");
        if (uri) {
            webkit_web_view_load_uri(view, uri);
            g_free(uri);
        } else status_message("tab-open: invalid URL or query");
    } else if (!strcmp(line, "tab-close") || !strcmp(line, "close")) {
        tabs_close_active();
    } else if (!strcmp(line, "back")) {
        webkit_web_view_go_back(view);
    } else if (!strcmp(line, "forward")) {
        webkit_web_view_go_forward(view);
    } else if (!strcmp(line, "reload")) {
        webkit_web_view_reload(view);
    } else if (!strcmp(line, "stop")) {
        webkit_web_view_stop_loading(view);
        browser_set_page_progress(0.0, FALSE);
    } else if (!strcmp(line, "home")) {
        webkit_web_view_load_uri(view, HOME_URI);
    } else if (!strcmp(line, "settings") || !strcmp(line, "set")) {
        config_show_dialog();
    } else if (!strcmp(line, "disown")) {
        disown_process();
        status_message("disowned: safe to close the terminal");
    } else if (!strcmp(line, "quit") || !strcmp(line, "q")) {
        gtk_main_quit();
    } else if (!strcmp(line, "help")) {
        status_message(":open <url|search>  :tab-open  :tab-close  :back  :forward  :reload  :stop  :home  :settings  :disown  :quit");
    } else {
        char *message = g_strdup_printf("unknown command: %s (try :help)", line);
        status_message(message);
        g_free(message);
    }
    g_free(line);
    hide_command_prompt();
}

static void on_command_activate(GtkEntry *e, gpointer data)
{
    execute_command(gtk_entry_get_text(e));
}

static gboolean on_command_key(GtkWidget *widget, GdkEventKey *event, gpointer data)
{
    if (event->keyval == GDK_KEY_Escape) {
        hide_command_prompt();
        return TRUE;
    }
    return FALSE;
}

static void set_preferred_languages(const char *value)
{
    char **raw = g_strsplit(value ? value : "", ",", -1);
    GPtrArray *languages = g_ptr_array_new();
    for (int i = 0; raw[i]; i++) {
        char *language = g_strstrip(raw[i]);
        if (*language) g_ptr_array_add(languages, language);
    }
    g_ptr_array_add(languages, NULL);
    if (ctx)
        webkit_web_context_set_preferred_languages(ctx, (const char * const *)languages->pdata);
    g_ptr_array_unref(languages);
    g_strfreev(raw);
}

static void apply_initial_environment(void)
{
    if (config.timezone && *config.timezone) {
        g_setenv("TZ", config.timezone, TRUE);
        tzset();
    }
}

int main(int argc, char **argv)
{
    gboolean disown_at_start = FALSE;
    const char *initial_argument = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--disown")) disown_at_start = TRUE;
        else if (!initial_argument) initial_argument = argv[i];
    }
    if (disown_at_start) disown_process();
    /* Remove Monivo-specific options before GTK parses its own command-line flags. */
    int gtk_argc = 1;
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--disown")) argv[gtk_argc++] = argv[i];
    argv[gtk_argc] = NULL;
    argc = gtk_argc;

    config_init();
    initial_timezone = g_strdup(config.timezone ? config.timezone : "");
    apply_initial_environment();
    gtk_init(&argc, &argv);

    /* Keep WebKit's normal persistent profile, but apply the timezone at
       construction because WebKit exposes this property as construct-only. */
    ctx = WEBKIT_WEB_CONTEXT(g_object_new(WEBKIT_TYPE_WEB_CONTEXT,
        "time-zone-override", (config.timezone && *config.timezone) ? config.timezone : NULL,
        NULL));
    /* Initialize the persistent favicon database before creating the first view.
       NULL selects WebKit's platform-default cache directory. */
    webkit_web_context_set_favicon_database_directory(ctx, NULL);
    /* Must be configured before the first WebKit web process is created. */
    webkit_web_context_set_sandbox_enabled(ctx, TRUE);
    WebKitWebsiteDataManager *website_data = webkit_web_context_get_website_data_manager(ctx);
    webkit_website_data_manager_set_tls_errors_policy(website_data, WEBKIT_TLS_ERRORS_POLICY_FAIL);
    webkit_website_data_manager_set_itp_enabled(website_data, TRUE);
    webkit_website_data_manager_set_persistent_credential_storage_enabled(website_data, FALSE);
    webkit_web_context_register_uri_scheme(ctx, "monivo", on_scheme, NULL, NULL);
    g_signal_connect(ctx, "download-started", G_CALLBACK(on_download_started), NULL);
    set_preferred_languages(config.languages);

    ucm = webkit_user_content_manager_new();
    webkit_user_content_manager_register_script_message_handler_in_world(ucm, "monivo_scroll", "monivo");
    g_signal_connect(ucm, "script-message-received::monivo_scroll", G_CALLBACK(on_scroll_message), NULL);
    update_user_scripts();

    win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(win), "Monivo");
    gtk_window_set_default_size(GTK_WINDOW(win), config.window_width, config.window_height);
    g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    g_signal_connect(win, "key-press-event", G_CALLBACK(keybinds_on_key), NULL);

    /* qutebrowser layout: tab bar, page, one status bar. Nothing else. */
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    tab_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 1);
    gtk_box_set_homogeneous(GTK_BOX(tab_box), TRUE);
    gtk_widget_set_hexpand(tab_box, TRUE);
    tab_scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tab_scroller), GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(tab_scroller), GTK_SHADOW_NONE);
    gtk_container_add(GTK_CONTAINER(tab_scroller), tab_box);
    g_signal_connect(tab_scroller, "size-allocate", G_CALLBACK(tabs_on_scroller_allocate), NULL);
    GtkWidget *tabs_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(tabs_row), "tabbar");
    gtk_box_pack_start(GTK_BOX(tabs_row), tab_scroller, TRUE, TRUE, 0);

    content_stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(content_stack), GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_widget_set_hexpand(content_stack, TRUE);
    gtk_widget_set_vexpand(content_stack, TRUE);

    GtkWidget *statusbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(statusbar), "statusbar");

    /* left: messages / hovered link, or the command prompt */
    status = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(status), 0.0);
    gtk_widget_set_hexpand(status, TRUE);
    gtk_box_pack_start(GTK_BOX(statusbar), status, TRUE, TRUE, 0);

    command_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_no_show_all(command_box, TRUE);
    GtkWidget *command_prefix = gtk_label_new(":");
    gtk_widget_show(command_prefix);   /* no_show_all above skips these, so show them now */
    gtk_box_pack_start(GTK_BOX(command_box), command_prefix, FALSE, FALSE, 0);
    command_entry = gtk_entry_new();
    gtk_widget_set_hexpand(command_entry, TRUE);
    gtk_entry_set_has_frame(GTK_ENTRY(command_entry), FALSE);
    g_signal_connect(command_entry, "activate", G_CALLBACK(on_command_activate), NULL);
    g_signal_connect(command_entry, "key-press-event", G_CALLBACK(on_command_key), NULL);
    gtk_widget_show(command_entry);
    gtk_box_pack_start(GTK_BOX(command_box), command_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(statusbar), command_box, TRUE, TRUE, 0);

    /* right: load/download progress, URL, [scroll], [tab/total] */
    tabpos_label = gtk_label_new("[1/1]");
    gtk_style_context_add_class(gtk_widget_get_style_context(tabpos_label), "status-dim");
    gtk_box_pack_end(GTK_BOX(statusbar), tabpos_label, FALSE, FALSE, 0);
    scroll_label = gtk_label_new("[top]");
    gtk_style_context_add_class(gtk_widget_get_style_context(scroll_label), "status-dim");
    gtk_box_pack_end(GTK_BOX(statusbar), scroll_label, FALSE, FALSE, 0);
    url_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(url_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(url_label), 80);
    gtk_box_pack_end(GTK_BOX(statusbar), url_label, FALSE, FALSE, 0);
    progress_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(progress_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(progress_label), 62);
    gtk_box_pack_end(GTK_BOX(statusbar), progress_label, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(box), tabs_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), content_stack, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(box), statusbar, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(win), box);

    apply_css();
    tabs_initialize();
    tabs_add(TRUE, FALSE);
    start_uri = initial_argument ? resolve_input(initial_argument) : NULL;
    if (!start_uri) start_uri = g_strdup(HOME_URI);
    setup_filters();

    gtk_widget_show_all(win);
    tabs_update_widths();
    gtk_main();

    config_save();
    if (filter_store) g_object_unref(filter_store);
    if (adblock_filter) g_object_unref(adblock_filter);
    for (int i = 0; i < 2; i++) if (ns_filter[i]) g_object_unref(ns_filter[i]);
    if (active_downloads) g_ptr_array_unref(active_downloads);
    g_free(adblock_id);
    g_free(initial_timezone);
    return 0;
}
