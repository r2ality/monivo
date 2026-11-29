/*
 * "Adblock update": download the filter lists, save them next to config.ini,
 * add them to the configured filter paths and apply them right away.
 *
 * The lists are EasyList + EasyPrivacy. To use other lists, edit `sources` below.
 * Everything runs asynchronously on libsoup; the UI never blocks on the network.
 */
#include "browser.h"

#include <libsoup/soup.h>
#include <glib/gstdio.h>
#include <string.h>

typedef struct {
    const char *file;     /* saved as <config dir>/monivo/filters/<file> */
    const char *url;
} ListSource;

static const ListSource sources[] = {
    { "easylist.txt",    "https://easylist.to/easylist/easylist.txt" },
    { "easyprivacy.txt", "https://easylist.to/easylist/easyprivacy.txt" },
};
#define N_SOURCES G_N_ELEMENTS(sources)
#define MAX_LIST_BYTES (24u * 1024u * 1024u)

typedef struct {
    SoupSession *session;
    guint pending;
    guint saved;
    GString *failures;
    AdblockUpdateDone done;
    gpointer data;
} Update;

typedef struct {
    Update *update;
    const ListSource *source;
    SoupMessage *message;
} Job;

static gboolean running;

gboolean adblock_update_running(void)
{
    return running;
}

static char *filters_dir(void)
{
    return g_build_filename(g_get_user_config_dir(), "monivo", "filters", NULL);
}

/* Reject HTML error pages and other junk: an ABP list starts with "[Adblock" or a "!" comment. */
static gboolean looks_like_filter_list(const char *data, gsize length)
{
    if (length < 64 || length > MAX_LIST_BYTES) return FALSE;
    if (length >= 3 && (guchar)data[0] == 0xEF && (guchar)data[1] == 0xBB && (guchar)data[2] == 0xBF) {
        data += 3;
        length -= 3;
    }
    return data[0] == '!' || (length >= 8 && !g_ascii_strncasecmp(data, "[Adblock", 8));
}

static void list_add_path(const char *path)
{
    char **lines = g_strsplit(config.adblock_list ? config.adblock_list : "", "\n", -1);
    gboolean found = FALSE;
    for (int i = 0; lines[i]; i++)
        if (!strcmp(g_strstrip(lines[i]), path)) found = TRUE;
    g_strfreev(lines);
    if (found) return;

    GString *list = g_string_new(config.adblock_list ? config.adblock_list : "");
    if (list->len && list->str[list->len - 1] != '\n') g_string_append_c(list, '\n');
    g_string_append(list, path);
    g_free(config.adblock_list);
    config.adblock_list = g_string_free(list, FALSE);
}

static void update_finish(Update *update)
{
    gboolean ok = update->saved > 0;
    char *message;

    if (ok) {
        /* Make sure every downloaded list is in the filter paths, then apply. */
        char *dir = filters_dir();
        for (guint i = 0; i < N_SOURCES; i++) {
            char *path = g_build_filename(dir, sources[i].file, NULL);
            if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) list_add_path(path);
            g_free(path);
        }
        g_free(dir);
        config.adblock_enabled = TRUE;
        config_save();
        browser_apply_config(TRUE);       /* converts, compiles and reloads the open tabs */

        message = update->failures->len
            ? g_strdup_printf("Adblock: updated %u of %u lists (failed: %s)",
                              update->saved, (guint)N_SOURCES, update->failures->str)
            : g_strdup_printf("Adblock: %u lists updated and applied", update->saved);
    } else {
        message = g_strdup_printf("Adblock update failed: %s",
                                  update->failures->len ? update->failures->str : "no lists downloaded");
    }

    if (update->done) update->done(ok, message, update->data);
    browser_message(message);
    g_free(message);

    running = FALSE;
    g_object_unref(update->session);
    g_string_free(update->failures, TRUE);
    g_free(update);
}

static void note_failure(Update *update, const char *file, const char *why)
{
    if (update->failures->len) g_string_append(update->failures, ", ");
    g_string_append_printf(update->failures, "%s (%s)", file, why);
    g_printerr("monivo: adblock update: %s: %s\n", file, why);
}

static void on_list_fetched(GObject *object, GAsyncResult *result, gpointer data)
{
    Job *job = data;
    Update *update = job->update;
    GError *error = NULL;
    GBytes *bytes = soup_session_send_and_read_finish(SOUP_SESSION(object), result, &error);

    if (!bytes) {
        note_failure(update, job->source->file, error ? error->message : "download failed");
        g_clear_error(&error);
    } else if (soup_message_get_status(job->message) != SOUP_STATUS_OK) {
        char *why = g_strdup_printf("HTTP %u", soup_message_get_status(job->message));
        note_failure(update, job->source->file, why);
        g_free(why);
    } else {
        gsize length = 0;
        const char *content = g_bytes_get_data(bytes, &length);
        if (!content || !looks_like_filter_list(content, length)) {
            note_failure(update, job->source->file, "not a filter list");
        } else {
            char *dir = filters_dir();
            char *path = g_build_filename(dir, job->source->file, NULL);
            g_mkdir_with_parents(dir, 0700);
            /* g_file_set_contents writes to a temp file and renames: a failed update never
               leaves a half-written list behind. */
            if (g_file_set_contents(path, content, (gssize)length, &error)) {
                update->saved++;
            } else {
                note_failure(update, job->source->file, error ? error->message : "cannot save");
                g_clear_error(&error);
            }
            g_free(path);
            g_free(dir);
        }
    }

    if (bytes) g_bytes_unref(bytes);
    g_object_unref(job->message);
    g_free(job);
    if (--update->pending == 0)
        update_finish(update);
}

void adblock_update_start(AdblockUpdateDone done, gpointer data)
{
    if (running) return;
    running = TRUE;

    Update *update = g_new0(Update, 1);
    update->session = g_object_new(SOUP_TYPE_SESSION,
        "user-agent", "Monivo adblock-update", "timeout", 60u, NULL);
    update->failures = g_string_new(NULL);
    update->pending = N_SOURCES;
    update->done = done;
    update->data = data;
    browser_message("Adblock: downloading lists…");

    /* Start every job only after `pending` is final so an early callback cannot finish us. */
    for (guint i = 0; i < N_SOURCES; i++) {
        Job *job = g_new0(Job, 1);
        job->update = update;
        job->source = &sources[i];
        job->message = soup_message_new(SOUP_METHOD_GET, sources[i].url);
        if (!job->message) {
            note_failure(update, sources[i].file, "bad URL");
            g_free(job);
            if (--update->pending == 0) {
                update_finish(update);
                return;
            }
            continue;
        }
        soup_session_send_and_read_async(update->session, job->message, G_PRIORITY_DEFAULT,
                                         NULL, on_list_fetched, job);
    }
}
