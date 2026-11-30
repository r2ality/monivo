/* Tab lifecycle, layout, and per-view navigation. */
#include "browser.h"
#include <string.h>

typedef struct {
    WebKitWebView *view;
    GtkWidget *container, *indicator, *favicon, *label;
    char *stack_name;
    gboolean load_when_ready;
} BrowserTab;

#define TAB_HEIGHT 20
#define TAB_GAP 1

static GPtrArray *tabs;
static BrowserTab *active_tab, *initial_tab;
static guint next_tab_id = 1;
static gboolean filters_ready = FALSE;

static BrowserTab *add_tab_internal(gboolean activate, gboolean load_home);
static void close_tab_internal(BrowserTab *tab);
static void select_tab(BrowserTab *tab);

/* ---------- navigation callbacks ---------- */

static void update_tab_favicon(BrowserTab *tab)
{
    if (!tab || !tab->view || !tab->favicon)
        return;

    cairo_surface_t *source = webkit_web_view_get_favicon(tab->view);
    if (!source || cairo_surface_get_type(source) != CAIRO_SURFACE_TYPE_IMAGE) {
        gtk_image_set_from_icon_name(GTK_IMAGE(tab->favicon), "web-browser", GTK_ICON_SIZE_MENU);
        return;
    }

    int source_width = cairo_image_surface_get_width(source);
    int source_height = cairo_image_surface_get_height(source);
    if (source_width <= 0 || source_height <= 0) {
        gtk_image_set_from_icon_name(GTK_IMAGE(tab->favicon), "web-browser", GTK_ICON_SIZE_MENU);
        return;
    }

    cairo_surface_t *scaled = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 16, 16);
    cairo_t *cr = cairo_create(scaled);
    cairo_scale(cr, 16.0 / source_width, 16.0 / source_height);
    cairo_set_source_surface(cr, source, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);

    GdkPixbuf *pixbuf = gdk_pixbuf_get_from_surface(scaled, 0, 0, 16, 16);
    if (pixbuf) {
        gtk_image_set_from_pixbuf(GTK_IMAGE(tab->favicon), pixbuf);
        g_object_unref(pixbuf);
    } else {
        gtk_image_set_from_icon_name(GTK_IMAGE(tab->favicon), "web-browser", GTK_ICON_SIZE_MENU);
    }
    cairo_surface_destroy(scaled);
}

static void on_favicon_changed(WebKitWebView *view, GParamSpec *pspec, gpointer data)
{
    update_tab_favicon((BrowserTab *)data);
}

static void update_tab_label(BrowserTab *tab)
{
    if (!tab || !tab->view || !tab->label)
        return;
    const char *title = webkit_web_view_get_title(tab->view);
    const char *uri = webkit_web_view_get_uri(tab->view);
    const char *text = (title && *title) ? title :
                       (!uri || g_str_has_prefix(uri, "monivo://")) ? "New Tab" : uri;
    guint number = 1;
    for (guint i = 0; tabs && i < tabs->len; i++) {
        if (g_ptr_array_index(tabs, i) == tab) { number = i + 1; break; }
    }
    char *display = g_strdup_printf("%u: %s", number, text);
    gtk_label_set_text(GTK_LABEL(tab->label), display);
    gtk_widget_set_tooltip_text(tab->container, text);
    g_free(display);
}

/* qutebrowser-style load indicator: blue while loading, green when done, red on error. */
static void set_indicator(BrowserTab *tab, const char *state)
{
    if (!tab || !tab->indicator) return;
    GtkStyleContext *style = gtk_widget_get_style_context(tab->indicator);
    gtk_style_context_remove_class(style, "ind-load");
    gtk_style_context_remove_class(style, "ind-done");
    gtk_style_context_remove_class(style, "ind-error");
    gtk_style_context_add_class(style, state);
}

static void update_window_title(BrowserTab *tab)
{
    const char *t = tab && tab->view ? webkit_web_view_get_title(tab->view) : NULL;
    char *s = (t && *t && strcmp(t, "Monivo")) ? g_strconcat(t, " - Monivo", NULL) : g_strdup("Monivo");
    gtk_window_set_title(GTK_WINDOW(win), s);
    g_free(s);
}

static void on_estimated_load_progress(WebKitWebView *v, GParamSpec *p, gpointer data)
{
    BrowserTab *tab = data;
    if (tab == active_tab && webkit_web_view_is_loading(v))
        browser_set_page_progress(webkit_web_view_get_estimated_load_progress(v), TRUE);
}

static void on_load_changed(WebKitWebView *v, WebKitLoadEvent ev, gpointer data)
{
    BrowserTab *tab = data;
    if (ev == WEBKIT_LOAD_STARTED) {
        set_indicator(tab, "ind-load");
        if (tab == active_tab) browser_set_page_progress(0.0, TRUE);
        update_tab_label(tab);
        return;
    }
    if (ev == WEBKIT_LOAD_FINISHED) {
        set_indicator(tab, "ind-done");
        if (tab == active_tab) {
            browser_set_page_progress(1.0, FALSE);
            browser_status_refresh();
        }
        update_tab_label(tab);
        return;
    }
    if (ev != WEBKIT_LOAD_COMMITTED)
        return;
    update_tab_label(tab);
    if (tab == active_tab) {
        update_window_title(tab);
        browser_status_refresh();
    }
}

static void on_uri(WebKitWebView *v, GParamSpec *p, gpointer data)
{
    if ((BrowserTab *)data == active_tab)
        browser_status_refresh();
}

static void on_mouse_target(WebKitWebView *v, WebKitHitTestResult *hit, guint modifiers, gpointer data)
{
    if ((BrowserTab *)data != active_tab) return;
    browser_link_hover(webkit_hit_test_result_context_is_link(hit)
                       ? webkit_hit_test_result_get_link_uri(hit) : NULL);
}

static void on_title(WebKitWebView *v, GParamSpec *p, gpointer data)
{
    BrowserTab *tab = data;
    update_tab_label(tab);
    if (tab == active_tab)
        update_window_title(tab);
}

static gboolean on_load_failed(WebKitWebView *v, WebKitLoadEvent ev, const char *uri,
                               GError *err, gpointer u)
{
    /* cancelled loads and loads turned into downloads are not errors */
    if (err && (err->domain == WEBKIT_POLICY_ERROR ||
        g_error_matches(err, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED))) {
        if (u == active_tab) browser_set_page_progress(0.0, FALSE);
        return FALSE;
    }
    if (u == active_tab) browser_set_page_progress(0.0, FALSE);
    set_indicator(u, "ind-error");
    if (!err) return FALSE;

    char *m = g_markup_escape_text(err->message ? err->message : "Unknown loading error", -1);
    char *l = g_markup_escape_text(uri ? uri : "(unknown address)", -1);
    char *html = g_strdup_printf(
        "<html><body style='font:16px system-ui,sans-serif;padding:3em'>"
        "<h3>Can't load page</h3><p>%s</p><p style='color:#888'>%s</p></body></html>", m, l);
    webkit_web_view_load_alternate_html(v, html, uri ? uri : HOME_URI, NULL);
    g_free(m);
    g_free(l);
    g_free(html);
    return TRUE;
}

static gboolean on_permission_request(WebKitWebView *v, WebKitPermissionRequest *request, gpointer data)
{
    /* No site receives camera, microphone, geolocation, notification or device permission by default. */
    webkit_permission_request_deny(request);
    return TRUE;
}

static void apply_view_settings(WebKitWebView *web_view)
{
    WebKitSettings *settings = webkit_web_view_get_settings(web_view);
    gboolean strict = config.noscript_enabled && config.noscript_mode == 1;

    /* Conservative WebKit defaults. The WebKitGTK package supplies the engine security patches. */
    webkit_settings_set_enable_developer_extras(settings, FALSE);
    webkit_settings_set_enable_dns_prefetching(settings, FALSE);
    webkit_settings_set_enable_html5_local_storage(settings, FALSE);
    webkit_settings_set_enable_html5_database(settings, FALSE);
    webkit_settings_set_enable_hyperlink_auditing(settings, FALSE);
    webkit_settings_set_enable_offline_web_application_cache(settings, FALSE);
    webkit_settings_set_allow_modal_dialogs(settings, FALSE);
    webkit_settings_set_enable_java(settings, FALSE);
    webkit_settings_set_enable_plugins(settings, FALSE);
    webkit_settings_set_enable_webrtc(settings, FALSE);
    webkit_settings_set_enable_media_stream(settings, FALSE);
    webkit_settings_set_enable_encrypted_media(settings, FALSE);
    webkit_settings_set_enable_webgl(settings, FALSE);
    webkit_settings_set_enable_page_cache(settings, FALSE);
    webkit_settings_set_allow_file_access_from_file_urls(settings, FALSE);
    webkit_settings_set_allow_universal_access_from_file_urls(settings, FALSE);
    webkit_settings_set_allow_top_navigation_to_data_urls(settings, FALSE);
    webkit_settings_set_javascript_can_open_windows_automatically(settings, FALSE);
    webkit_settings_set_javascript_can_access_clipboard(settings, FALSE);
    webkit_settings_set_media_playback_requires_user_gesture(settings, TRUE);

    webkit_settings_set_enable_javascript(settings, !strict);
    webkit_settings_set_enable_media(settings, !strict);
    webkit_settings_set_enable_mediasource(settings, !strict);
    webkit_settings_set_enable_webaudio(settings, !strict);
    if (config.user_agent_enabled && config.user_agent && *config.user_agent)
        webkit_settings_set_user_agent(settings, config.user_agent);
    else
        webkit_settings_set_user_agent(settings, NULL);
}

void tabs_apply_settings(void)
{
    if (!tabs) return;
    for (guint i = 0; i < tabs->len; i++) {
        BrowserTab *tab = g_ptr_array_index(tabs, i);
        if (tab && tab->view) apply_view_settings(tab->view);
    }
}

void tabs_reload_all(void)
{
    if (!tabs) return;
    for (guint i = 0; i < tabs->len; i++) {
        BrowserTab *tab = g_ptr_array_index(tabs, i);
        if (tab && tab->view) webkit_web_view_reload(tab->view);
    }
}

static gboolean on_policy(WebKitWebView *v, WebKitPolicyDecision *d,
                          WebKitPolicyDecisionType type, gpointer u)
{
    if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        WebKitNavigationAction *a =
            webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(d));
        /* Block unsolicited popups whenever NoScript-style protection is enabled. */
        if (!(config.noscript_enabled && !webkit_navigation_action_is_user_gesture(a))) {
            const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(a));
            if (uri && *uri) {
                BrowserTab *tab = add_tab_internal(TRUE, FALSE);
                webkit_web_view_load_uri(tab->view, uri);
            }
        }
        webkit_policy_decision_ignore(d);
        return TRUE;
    }
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
        WebKitURIResponse *r = webkit_response_policy_decision_get_response(WEBKIT_RESPONSE_POLICY_DECISION(d));
        SoupMessageHeaders *h = webkit_uri_response_get_http_headers(r);
        const char *cd = h ? soup_message_headers_get_one(h, "Content-Disposition") : NULL;
        /* anything we can't display, or that asks to be saved, becomes a download */
        if (!webkit_web_view_can_show_mime_type(v, webkit_uri_response_get_mime_type(r)) ||
            (cd && !g_ascii_strncasecmp(cd, "attachment", 10))) {
            webkit_policy_decision_download(d);
            return TRUE;
        }
    }
    return FALSE;
}

/* ---------- tabs ---------- */

static void select_tab(BrowserTab *tab)
{
    if (!tab || !tab->view)
        return;
    active_tab = tab;
    view = tab->view;
    gtk_stack_set_visible_child(GTK_STACK(content_stack), GTK_WIDGET(tab->view));

    for (guint i = 0; i < tabs->len; i++) {
        BrowserTab *item = g_ptr_array_index(tabs, i);
        GtkStyleContext *style = gtk_widget_get_style_context(item->container);
        if (item == tab)
            gtk_style_context_add_class(style, "tab-active");
        else
            gtk_style_context_remove_class(style, "tab-active");
    }

    update_tab_label(tab);
    update_window_title(tab);
    browser_set_page_progress(webkit_web_view_get_estimated_load_progress(tab->view),
                              webkit_web_view_is_loading(tab->view));
    gtk_widget_grab_focus(GTK_WIDGET(tab->view));
    browser_status_refresh();
}

void tabs_update_widths(void)
{
    if (!tabs || tabs->len == 0 || !tab_scroller)
        return;
    int available = gtk_widget_get_allocated_width(tab_scroller);
    if (available <= 1)
        return;
    int width = (available - TAB_GAP * ((int)tabs->len - 1)) / (int)tabs->len;
    if (width < 68) width = 68;       /* overflow scrolls rather than making tabs unusable */
    gboolean changed = FALSE;
    for (guint i = 0; i < tabs->len; i++) {
        BrowserTab *tab = g_ptr_array_index(tabs, i);
        int old_width = -1, old_height = -1;
        gtk_widget_get_size_request(tab->container, &old_width, &old_height);
        if (old_width != width || old_height != TAB_HEIGHT) {
            gtk_widget_set_size_request(tab->container, width, TAB_HEIGHT);
            changed = TRUE;
        }
    }
    if (changed)
        gtk_widget_queue_resize(tab_box);
}

void tabs_on_scroller_allocate(GtkWidget *widget, GtkAllocation *allocation, gpointer data)
{
    tabs_update_widths();
}

static gboolean scroll_tabs_to_end(gpointer data)
{
    if (tab_scroller) {
        GtkAdjustment *adjustment = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(tab_scroller));
        double end = gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment);
        if (end < gtk_adjustment_get_lower(adjustment))
            end = gtk_adjustment_get_lower(adjustment);
        gtk_adjustment_set_value(adjustment, end);
    }
    return G_SOURCE_REMOVE;
}

/* Left click selects, middle click closes (qutebrowser's default). */
static gboolean on_tab_click(GtkWidget *widget, GdkEventButton *event, gpointer data)
{
    if (event->type != GDK_BUTTON_PRESS) return FALSE;
    if (event->button == 1) select_tab((BrowserTab *)data);
    else if (event->button == 2) close_tab_internal((BrowserTab *)data);
    else return FALSE;
    return TRUE;
}

static BrowserTab *add_tab_internal(gboolean activate, gboolean load_home)
{
    BrowserTab *tab = g_new0(BrowserTab, 1);
    tab->stack_name = g_strdup_printf("tab-%u", next_tab_id++);
    /* Every tab gets the same context and content manager explicitly, so filters,
       the canvas script and the scroll-position script apply to all of them. */
    if (tabs->len > 0) {
        BrowserTab *related = active_tab ? active_tab : g_ptr_array_index(tabs, 0);
        tab->view = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW,
            "web-context", ctx, "user-content-manager", ucm,
            "related-view", related->view, NULL));
    } else {
        tab->view = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW,
            "web-context", ctx, "user-content-manager", ucm, NULL));
    }
    apply_view_settings(tab->view);

    /* Keep WebKit's viewport tied to the window allocation on every resize. */
    gtk_widget_set_hexpand(GTK_WIDGET(tab->view), TRUE);
    gtk_widget_set_vexpand(GTK_WIDGET(tab->view), TRUE);
    gtk_widget_set_halign(GTK_WIDGET(tab->view), GTK_ALIGN_FILL);
    gtk_widget_set_valign(GTK_WIDGET(tab->view), GTK_ALIGN_FILL);

    /* [indicator][favicon] 1: title -- one flat strip, no buttons. */
    tab->container = gtk_event_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(tab->container), "tab");
    GtkWidget *tab_content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    tab->indicator = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(tab->indicator), "tab-ind");
    gtk_style_context_add_class(gtk_widget_get_style_context(tab->indicator), "ind-done");
    tab->favicon = gtk_image_new_from_icon_name("web-browser", GTK_ICON_SIZE_MENU);
    gtk_widget_set_size_request(tab->favicon, 16, 16);
    gtk_widget_set_margin_end(tab->favicon, 5);
    tab->label = gtk_label_new("New Tab");
    gtk_label_set_ellipsize(GTK_LABEL(tab->label), PANGO_ELLIPSIZE_END);
    gtk_label_set_single_line_mode(GTK_LABEL(tab->label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(tab->label), 0.0f);
    gtk_widget_set_margin_end(tab->label, 8);
    gtk_box_pack_start(GTK_BOX(tab_content), tab->indicator, FALSE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(tab_content), tab->favicon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(tab_content), tab->label, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(tab->container), tab_content);

    g_signal_connect(tab->container, "button-press-event", G_CALLBACK(on_tab_click), tab);
    g_signal_connect(tab->view, "load-changed", G_CALLBACK(on_load_changed), tab);
    g_signal_connect(tab->view, "notify::estimated-load-progress", G_CALLBACK(on_estimated_load_progress), tab);
    g_signal_connect(tab->view, "load-failed", G_CALLBACK(on_load_failed), tab);
    g_signal_connect(tab->view, "decide-policy", G_CALLBACK(on_policy), tab);
    g_signal_connect(tab->view, "permission-request", G_CALLBACK(on_permission_request), tab);
    g_signal_connect(tab->view, "notify::title", G_CALLBACK(on_title), tab);
    g_signal_connect(tab->view, "notify::uri", G_CALLBACK(on_uri), tab);
    g_signal_connect(tab->view, "notify::favicon", G_CALLBACK(on_favicon_changed), tab);
    g_signal_connect(tab->view, "mouse-target-changed", G_CALLBACK(on_mouse_target), tab);

    gtk_box_pack_start(GTK_BOX(tab_box), tab->container, TRUE, TRUE, 0);
    gtk_stack_add_named(GTK_STACK(content_stack), GTK_WIDGET(tab->view), tab->stack_name);
    g_ptr_array_add(tabs, tab);
    for (guint i = 0; i < tabs->len; i++)
        update_tab_label(g_ptr_array_index(tabs, i));
    if (!initial_tab)
        initial_tab = tab;
    tabs_update_widths();
    gtk_widget_queue_resize(tab_scroller);
    gtk_widget_show_all(tab->container);
    gtk_widget_show(GTK_WIDGET(tab->view));
    update_tab_favicon(tab);

    if (activate) {
        select_tab(tab);
        g_idle_add(scroll_tabs_to_end, NULL);
    } else {
        browser_status_refresh();
    }
    if (load_home) {
        if (filters_ready)
            webkit_web_view_load_uri(tab->view, HOME_URI);
        else
            tab->load_when_ready = TRUE;
    }
    return tab;
}

static void close_tab_internal(BrowserTab *tab)
{
    if (!tab || !tabs || tabs->len == 0)
        return;
    if (tabs->len == 1) {
        webkit_web_view_load_uri(tab->view, HOME_URI);
        return;
    }

    guint index = 0;
    while (index < tabs->len && g_ptr_array_index(tabs, index) != tab)
        index++;
    if (index == tabs->len)
        return;
    gboolean was_active = (tab == active_tab);
    gboolean was_initial = (tab == initial_tab);

    g_signal_handlers_disconnect_by_data(tab->view, tab);
    g_signal_handlers_disconnect_by_data(tab->container, tab);
    webkit_web_view_stop_loading(tab->view);
    gtk_container_remove(GTK_CONTAINER(content_stack), GTK_WIDGET(tab->view));
    gtk_container_remove(GTK_CONTAINER(tab_box), tab->container);
    g_ptr_array_remove_index(tabs, index);
    for (guint i = 0; i < tabs->len; i++)
        update_tab_label(g_ptr_array_index(tabs, i));
    if (was_initial)
        initial_tab = g_ptr_array_index(tabs, index < tabs->len ? index : tabs->len - 1);

    if (was_active) {
        active_tab = NULL;
        view = NULL;
    }
    g_free(tab->stack_name);
    g_free(tab);

    if (was_active) {
        guint next = index < tabs->len ? index : tabs->len - 1;
        select_tab(g_ptr_array_index(tabs, next));
    } else {
        browser_status_refresh();
    }
    tabs_update_widths();
    gtk_widget_queue_resize(tab_scroller);
}



void tabs_get_position(guint *index, guint *count)
{
    guint position = 1;
    for (guint i = 0; tabs && i < tabs->len; i++)
        if (g_ptr_array_index(tabs, i) == active_tab) { position = i + 1; break; }
    if (index) *index = position;
    if (count) *count = tabs && tabs->len ? tabs->len : 1;
}

void tabs_initialize(void)
{
    if (!tabs)
        tabs = g_ptr_array_new();
}

void tabs_add(gboolean activate, gboolean load_home)
{
    if (!tabs)
        tabs_initialize();
    (void)add_tab_internal(activate, load_home);
}

void tabs_close_active(void)
{
    close_tab_internal(active_tab);
}

void tabs_cycle(int direction)
{
    if (!tabs || tabs->len < 2 || !active_tab)
        return;

    guint index = 0;
    while (index < tabs->len && g_ptr_array_index(tabs, index) != active_tab)
        index++;
    if (index == tabs->len)
        return;

    int count = (int)tabs->len;
    int next = ((int)index + (direction % count) + count) % count;
    select_tab(g_ptr_array_index(tabs, (guint)next));
}

void tabs_filters_ready(const char *initial_uri)
{
    filters_ready = TRUE;
    if (initial_tab && initial_tab->view)
        webkit_web_view_load_uri(initial_tab->view, initial_uri ? initial_uri : HOME_URI);

    for (guint i = 0; tabs && i < tabs->len; i++) {
        BrowserTab *tab = g_ptr_array_index(tabs, i);
        if (tab != initial_tab && tab->load_when_ready) {
            tab->load_when_ready = FALSE;
            webkit_web_view_load_uri(tab->view, HOME_URI);
        }
    }
}

void tabs_on_new_tab_button(GtkButton *button, gpointer data)
{
    tabs_add(TRUE, TRUE);
}
