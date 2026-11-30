#ifndef MONIVO_CONFIG_H
#define MONIVO_CONFIG_H

#include <gtk/gtk.h>

typedef struct {
    char *name;
    char *url;
} SearchEngine;

typedef enum {
    MONIVO_THEME_GTK = 0,
    MONIVO_THEME_QT,
    MONIVO_THEME_DARK,
    MONIVO_THEME_AMOLED,
    MONIVO_THEME_LIGHT
} MonivoTheme;

typedef struct {
    GPtrArray *engines;             /* SearchEngine* */
    int default_engine;
    gboolean adblock_enabled;
    char *adblock_list;             /* newline-separated ABP filter file paths */
    gboolean noscript_enabled;
    int noscript_mode;              /* 0 = standard, 1 = strict */
    char *timezone;                 /* empty = system default */
    char *languages;                /* comma-separated */
    int canvas_mode;                /* 0 = off, 1 = block, 2 = noise */
    gboolean user_agent_enabled;
    char *user_agent;
    MonivoTheme theme;
    int window_width;
    int window_height;
    char *download_dir;             /* folder used by the download chooser / fixed destination */
    gboolean always_use_download_dir; /* skip the per-download save dialog */
} MonivoConfig;

extern MonivoConfig config;

void config_init(void);
void config_save(void);
void config_show_dialog(void);
const char *config_theme_id(void);
gboolean config_theme_is_dark(void);

#endif
