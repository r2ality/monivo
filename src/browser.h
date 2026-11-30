/* Shared interfaces for Monivo's small C modules. */
#ifndef MONIVO_BROWSER_H
#define MONIVO_BROWSER_H

#include <gtk/gtk.h>
#include <webkit2/webkit2.h>
#include "config.h"

#define HOME_URI "monivo://home"

extern GtkWidget *win, *status;
extern GtkWidget *tab_box, *tab_scroller, *content_stack;
extern WebKitWebView *view;
extern WebKitWebContext *ctx;
extern WebKitUserContentManager *ucm;

void focus_command(void);
void browser_set_page_progress(double progress, gboolean loading);
void browser_command_prompt_open(void);
void browser_message(const char *text);          /* transient text, left side of the status bar */
void browser_link_hover(const char *uri);        /* NULL clears */
void browser_status_refresh(void);               /* URL, [scroll] and [tab/total] */
void config_show_dialog(void);
void browser_apply_config(gboolean reload);
void tabs_initialize(void);
void tabs_add(gboolean activate, gboolean load_home);
void tabs_close_active(void);
void tabs_cycle(int direction);
void tabs_get_position(guint *index, guint *count);   /* 1-based index */
void tabs_filters_ready(const char *initial_uri);
void tabs_update_widths(void);
void tabs_on_scroller_allocate(GtkWidget *widget, GtkAllocation *allocation, gpointer data);
void tabs_on_new_tab_button(GtkButton *button, gpointer data);
void tabs_apply_settings(void);
void tabs_reload_all(void);
gboolean keybinds_on_key(GtkWidget *widget, GdkEventKey *event, gpointer data);

/* adblock_update.c */
typedef void (*AdblockUpdateDone)(gboolean ok, const char *message, gpointer data);
gboolean adblock_update_running(void);
void adblock_update_start(AdblockUpdateDone done, gpointer data);

#endif /* MONIVO_BROWSER_H */
