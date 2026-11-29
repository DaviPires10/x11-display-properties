/* rr.h - minimal XRandR backend for the display capplet
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef RR_H
#define RR_H

#include <glib.h>
#include <gdk/gdk.h>

typedef struct _XrrScreen     XrrScreen;
typedef struct _XrrConfig     XrrConfig;
typedef struct _XrrOutput     XrrOutput;
typedef struct _XrrOutputInfo XrrOutputInfo;
typedef struct _XrrMode       XrrMode;
typedef struct _XrrLabeler    XrrLabeler;

typedef enum
{
    XRR_ROTATION_0   = (1 << 0),
    XRR_ROTATION_90  = (1 << 1),
    XRR_ROTATION_180 = (1 << 2),
    XRR_ROTATION_270 = (1 << 3),
    XRR_REFLECT_X    = (1 << 4),
    XRR_REFLECT_Y    = (1 << 5)
} XrrRotation;

#define XRR_ERROR (xrr_error_quark ())

typedef enum {
    XRR_ERROR_UNKNOWN,
    XRR_ERROR_NO_RANDR_EXTENSION,
    XRR_ERROR_RANDR_ERROR,
    XRR_ERROR_BOUNDS_ERROR,
    XRR_ERROR_CRTC_ASSIGNMENT,
} XrrError;

GQuark xrr_error_quark (void);

/* Screen */

XrrScreen *xrr_screen_new       (GdkScreen *gdk_screen, GError **error);
void       xrr_screen_free      (XrrScreen *screen);
gboolean   xrr_screen_refresh   (XrrScreen *screen, GError **error);

void       xrr_screen_get_ranges (XrrScreen *screen,
                                 int       *min_width,
                                 int       *max_width,
                                 int       *min_height,
                                 int       *max_height);

XrrOutput *xrr_screen_get_output_by_name (XrrScreen  *screen,
                                         const char *name);
XrrMode  **xrr_screen_list_clone_modes   (XrrScreen  *screen);

/* Output */

XrrMode **xrr_output_list_modes (XrrOutput *output);

/* Mode */

guint xrr_mode_get_width  (XrrMode *mode);
guint xrr_mode_get_height (XrrMode *mode);
int   xrr_mode_get_freq   (XrrMode *mode);

/* Configuration */

XrrConfig *xrr_config_new_current (XrrScreen *screen, GError **error);
void       xrr_config_free        (XrrConfig *config);

XrrOutputInfo **xrr_config_get_outputs (XrrConfig *config);

gboolean xrr_config_get_clone (XrrConfig *config);
void     xrr_config_set_clone (XrrConfig *config, gboolean clone);

void     xrr_config_sanitize   (XrrConfig *config);
gboolean xrr_config_applicable (XrrConfig *config, XrrScreen *screen, GError **error);
gboolean xrr_config_apply_with_time (XrrConfig *config,
                                    XrrScreen *screen,
                                    guint32    timestamp,
                                    GError   **error);

/* Output info */

char *xrr_output_info_get_name (XrrOutputInfo *info);

gboolean xrr_output_info_is_connected (XrrOutputInfo *info);
gboolean xrr_output_info_is_active    (XrrOutputInfo *info);
void     xrr_output_info_set_active   (XrrOutputInfo *info, gboolean active);

void xrr_output_info_get_geometry (XrrOutputInfo *info,
                                  int *x, int *y, int *width, int *height);
void xrr_output_info_set_geometry (XrrOutputInfo *info,
                                  int x, int y, int width, int height);

int  xrr_output_info_get_refresh_rate (XrrOutputInfo *info);
void xrr_output_info_set_refresh_rate (XrrOutputInfo *info, int rate);

XrrRotation xrr_output_info_get_rotation (XrrOutputInfo *info);
void        xrr_output_info_set_rotation (XrrOutputInfo *info, XrrRotation rotation);

char *xrr_output_info_get_display_name (XrrOutputInfo *info);

gboolean xrr_output_info_get_primary (XrrOutputInfo *info);
void     xrr_output_info_set_primary (XrrOutputInfo *info, gboolean primary);

int xrr_output_info_get_preferred_width  (XrrOutputInfo *info);
int xrr_output_info_get_preferred_height (XrrOutputInfo *info);
int xrr_output_info_get_preferred_refresh_rate (XrrOutputInfo *info);

gpointer xrr_output_info_get_grab_info (XrrOutputInfo *info);
void     xrr_output_info_set_grab_info (XrrOutputInfo *info, gpointer grab_info);

/* Labeler: assigns a stable color to each output for the layout drawing */

XrrLabeler *xrr_labeler_new  (XrrConfig *config);
void        xrr_labeler_free (XrrLabeler *labeler);
void        xrr_labeler_hide (XrrLabeler *labeler);

void xrr_labeler_get_rgba_for_output (XrrLabeler    *labeler,
                                     XrrOutputInfo *info,
                                     GdkRGBA       *color);

#endif /* RR_H */
