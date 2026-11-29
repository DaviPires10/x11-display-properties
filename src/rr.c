/* rr.c - minimal XRandR backend for the display capplet
 *
 * Built on plain Xlib/XRandR calls so that the capplet only depends on
 * GTK, X11 and XRandR.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <math.h>
#include <string.h>

#include <gtk/gtk.h>
#include <glib/gi18n.h>
#include <gdk/gdkx.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>

#include "rr.h"

struct _XrrMode
{
    RRMode  id;
    guint   width;
    guint   height;
    int     freq;
};

struct _XrrOutput
{
    XrrScreen     *screen;
    RROutput       xid;
    char          *name;
    XRROutputInfo *info;
    XrrMode      **modes;      /* NULL-terminated, owned by the screen */
    int            n_modes;
};

struct _XrrScreen
{
    Display               *dpy;
    Window                 root;
    int                    screen_num;
    XRRScreenResources    *res;
    GPtrArray             *modes;      /* XrrMode * */
    GHashTable            *mode_by_id;
    XrrOutput            **outputs;    /* NULL-terminated */
    int                    n_outputs;
    XrrMode              **clone_modes;
    int                    min_width, max_width;
    int                    min_height, max_height;
};

struct _XrrOutputInfo
{
    XrrOutput  *output;
    RROutput    xid;
    RRCrtc      crtc;
    char       *name;
    char       *display_name;
    gboolean    connected;
    gboolean    active;
    gboolean    primary;
    int         x, y, width, height;
    int         refresh_rate;
    XrrRotation rotation;
    int         preferred_width;
    int         preferred_height;
    int         preferred_rate;
    gpointer    grab_info;
};

struct _XrrConfig
{
    XrrScreen       *screen;
    XrrOutputInfo  **outputs;  /* NULL-terminated */
    int              n_outputs;
    gboolean         clone;
};

struct _XrrLabeler
{
    XrrConfig *config;
    int        num_outputs;
    GdkRGBA   *palette;
    GtkWidget **windows;
};

GQuark
xrr_error_quark (void)
{
    return g_quark_from_static_string ("rr-error-quark");
}

static void
set_error (GError **error, XrrError code, const char *message)
{
    g_set_error_literal (error, XRR_ERROR, code, message);
}

static XrrMode *
mode_by_id (XrrScreen *screen, RRMode id)
{
    return g_hash_table_lookup (screen->mode_by_id, GSIZE_TO_POINTER (id));
}

static int
mode_frequency (const XRRModeInfo *info)
{
    if (info->hTotal == 0 || info->vTotal == 0)
        return 0;

    return (int) (info->dotClock / ((double) info->hTotal * info->vTotal) + 0.5);
}

static GHashTable *pnp_ids = NULL;
static gboolean pnp_ids_loaded = FALSE;

static void
load_pnp_ids (void)
{
    static const char *paths[] = {
        "/usr/share/hwdata/pnp.ids",
        "/usr/share/misc/pnp.ids",
        NULL
    };
    guint p;

    pnp_ids = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);

    for (p = 0; paths[p]; p++)
    {
        char *contents = NULL;
        char **lines;
        int i;

        if (!g_file_get_contents (paths[p], &contents, NULL, NULL))
            continue;

        lines = g_strsplit (contents, "\n", -1);
        for (i = 0; lines[i]; i++)
        {
            if (lines[i][0] && lines[i][1] && lines[i][2] &&
                lines[i][3] == '\t' && lines[i][4])
                g_hash_table_insert (pnp_ids,
                                     g_strndup (lines[i], 3),
                                     g_strdup (lines[i] + 4));
        }

        g_strfreev (lines);
        g_free (contents);
        break;
    }

    pnp_ids_loaded = TRUE;
}

static char *
get_edid_display_name (Display *dpy, RROutput xid)
{
    static const unsigned char header[8] =
        { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
    Atom edid_atom;
    Atom actual_type;
    int actual_format;
    unsigned long nitems, bytes_after;
    unsigned char *edid = NULL;
    char vendor_code[4];
    const char *vendor;
    int width_mm = -1;
    int height_mm = -1;
    int inches = -1;

    edid_atom = XInternAtom (dpy, "EDID", False);

    if (XRRGetOutputProperty (dpy, xid, edid_atom, 0, 128, False, False,
                              AnyPropertyType, &actual_type, &actual_format,
                              &nitems, &bytes_after, &edid) != Success ||
        edid == NULL || nitems < 128 ||
        memcmp (edid, header, sizeof (header)) != 0)
    {
        if (edid)
            XFree (edid);

        return NULL;
    }

    vendor_code[0] = ((edid[0x08] >> 2) & 0x1f) + 'A' - 1;
    vendor_code[1] = (((edid[0x08] & 0x03) << 3) |
                      ((edid[0x09] >> 5) & 0x07)) + 'A' - 1;
    vendor_code[2] = (edid[0x09] & 0x1f) + 'A' - 1;
    vendor_code[3] = '\0';

    if (edid[0x15] != 0 && edid[0x16] != 0)
    {
        width_mm = 10 * edid[0x15];
        height_mm = 10 * edid[0x16];
    }
    else if (edid[54 + 12] != 0 && edid[54 + 13] != 0)
    {
        width_mm = edid[54 + 12];
        height_mm = edid[54 + 13];
    }

    XFree (edid);

    if (!pnp_ids_loaded)
        load_pnp_ids ();

    vendor = pnp_ids ? g_hash_table_lookup (pnp_ids, vendor_code) : NULL;
    if (!vendor)
        vendor = vendor_code;

    if (width_mm > 0 && height_mm > 0)
    {
        double diagonal = sqrt (width_mm * width_mm + height_mm * height_mm);

        inches = (int) (diagonal / 25.4 + 0.5);
    }

    if (inches > 0)
        return g_strdup_printf ("%s %d\"", vendor, inches);

    return g_strdup (vendor);
}

static void
screen_clear (XrrScreen *screen)
{
    int i;

    if (screen->outputs)
    {
        for (i = 0; i < screen->n_outputs; i++)
        {
            XrrOutput *output = screen->outputs[i];

            if (!output)
                continue;

            g_free (output->name);
            g_free (output->modes);
            if (output->info)
                XRRFreeOutputInfo (output->info);
            g_free (output);
        }
        g_free (screen->outputs);
        screen->outputs = NULL;
        screen->n_outputs = 0;
    }

    g_free (screen->clone_modes);
    screen->clone_modes = NULL;

    if (screen->mode_by_id)
    {
        g_hash_table_destroy (screen->mode_by_id);
        screen->mode_by_id = NULL;
    }

    if (screen->modes)
    {
        g_ptr_array_free (screen->modes, TRUE);
        screen->modes = NULL;
    }

    if (screen->res)
    {
        XRRFreeScreenResources (screen->res);
        screen->res = NULL;
    }
}

static void
build_clone_modes (XrrScreen *screen)
{
    GPtrArray *clone = g_ptr_array_new ();
    guint m;

    for (m = 0; m < screen->modes->len; m++)
    {
        XrrMode *mode = g_ptr_array_index (screen->modes, m);
        int i;
        gboolean supported = TRUE;
        gboolean any_connected = FALSE;

        for (i = 0; i < screen->n_outputs; i++)
        {
            XrrOutput *output = screen->outputs[i];
            int j;
            gboolean found = FALSE;

            if (!output->info || output->info->connection != RR_Connected)
                continue;

            any_connected = TRUE;

            for (j = 0; j < output->n_modes; j++)
            {
                if (output->modes[j] == mode)
                {
                    found = TRUE;
                    break;
                }
            }

            if (!found)
            {
                supported = FALSE;
                break;
            }
        }

        if (any_connected && supported)
            g_ptr_array_add (clone, mode);
    }

    g_ptr_array_add (clone, NULL);
    screen->clone_modes = (XrrMode **) g_ptr_array_free (clone, FALSE);
}

static gboolean
screen_rebuild (XrrScreen *screen, GError **error)
{
    int event_base, error_base;
    int i;

    screen_clear (screen);

    if (!XRRQueryExtension (screen->dpy, &event_base, &error_base))
    {
        set_error (error, XRR_ERROR_NO_RANDR_EXTENSION,
                   "The X server does not support the RandR extension");
        return FALSE;
    }

    /* The non-current variant performs a full probe of every output and can
     * take hundreds of milliseconds; the cached variant is good enough and
     * keeps screen changes responsive. */
    screen->res = XRRGetScreenResourcesCurrent (screen->dpy, screen->root);
    if (!screen->res)
        screen->res = XRRGetScreenResources (screen->dpy, screen->root);
    if (!screen->res)
    {
        set_error (error, XRR_ERROR_RANDR_ERROR,
                   "Could not get the screen resources");
        return FALSE;
    }

    XRRGetScreenSizeRange (screen->dpy, screen->root,
                           &screen->min_width, &screen->min_height,
                           &screen->max_width, &screen->max_height);

    screen->modes = g_ptr_array_new_with_free_func (g_free);
    screen->mode_by_id = g_hash_table_new (g_direct_hash, g_direct_equal);

    for (i = 0; i < screen->res->nmode; i++)
    {
        XRRModeInfo *info = &screen->res->modes[i];
        XrrMode *mode = g_new0 (XrrMode, 1);

        mode->id = info->id;
        mode->width = info->width;
        mode->height = info->height;
        mode->freq = mode_frequency (info);

        g_ptr_array_add (screen->modes, mode);
        g_hash_table_insert (screen->mode_by_id, GSIZE_TO_POINTER (info->id), mode);
    }

    screen->outputs = g_new0 (XrrOutput *, screen->res->noutput + 1);

    for (i = 0; i < screen->res->noutput; i++)
    {
        XrrOutput *output = g_new0 (XrrOutput, 1);
        XRROutputInfo *info;
        int j;

        info = XRRGetOutputInfo (screen->dpy, screen->res,
                                 screen->res->outputs[i]);
        if (!info)
            continue;

        output->screen = screen;
        output->xid = screen->res->outputs[i];
        output->info = info;
        output->name = g_strdup (info->name ? info->name : "Unknown");

        output->modes = g_new0 (XrrMode *, info->nmode + 1);
        for (j = 0; j < info->nmode; j++)
        {
            XrrMode *mode = mode_by_id (screen, info->modes[j]);
            if (mode)
                output->modes[output->n_modes++] = mode;
        }

        screen->outputs[screen->n_outputs++] = output;
    }

    build_clone_modes (screen);

    return TRUE;
}

XrrScreen *
xrr_screen_new (GdkScreen *gdk_screen, GError **error)
{
    XrrScreen *screen;

    g_return_val_if_fail (gdk_screen != NULL, NULL);

    screen = g_new0 (XrrScreen, 1);
    screen->dpy = GDK_DISPLAY_XDISPLAY (gdk_screen_get_display (gdk_screen));
    screen->screen_num = gdk_x11_screen_get_screen_number (gdk_screen);
    screen->root = RootWindow (screen->dpy, screen->screen_num);

    if (!screen_rebuild (screen, error))
    {
        xrr_screen_free (screen);
        return NULL;
    }

    return screen;
}

void
xrr_screen_free (XrrScreen *screen)
{
    if (!screen)
        return;

    screen_clear (screen);
    g_free (screen);
}

gboolean
xrr_screen_refresh (XrrScreen *screen, GError **error)
{
    g_return_val_if_fail (screen != NULL, FALSE);

    return screen_rebuild (screen, error);
}

void
xrr_screen_get_ranges (XrrScreen *screen,
                      int       *min_width,
                      int       *max_width,
                      int       *min_height,
                      int       *max_height)
{
    g_return_if_fail (screen != NULL);

    if (min_width)
        *min_width = screen->min_width;
    if (max_width)
        *max_width = screen->max_width;
    if (min_height)
        *min_height = screen->min_height;
    if (max_height)
        *max_height = screen->max_height;
}

XrrOutput *
xrr_screen_get_output_by_name (XrrScreen  *screen,
                              const char *name)
{
    int i;

    g_return_val_if_fail (screen != NULL, NULL);

    for (i = 0; i < screen->n_outputs; i++)
    {
        if (g_strcmp0 (screen->outputs[i]->name, name) == 0)
            return screen->outputs[i];
    }

    return NULL;
}

XrrMode **
xrr_screen_list_clone_modes (XrrScreen *screen)
{
    g_return_val_if_fail (screen != NULL, NULL);

    return screen->clone_modes;
}

XrrMode **
xrr_output_list_modes (XrrOutput *output)
{
    g_return_val_if_fail (output != NULL, NULL);

    return output->modes;
}

guint
xrr_mode_get_width (XrrMode *mode)
{
    g_return_val_if_fail (mode != NULL, 0);

    return mode->width;
}

guint
xrr_mode_get_height (XrrMode *mode)
{
    g_return_val_if_fail (mode != NULL, 0);

    return mode->height;
}

int
xrr_mode_get_freq (XrrMode *mode)
{
    g_return_val_if_fail (mode != NULL, 0);

    return mode->freq;
}

static XrrOutputInfo *
find_info_by_xid (XrrConfig *config, RROutput xid)
{
    int i;

    for (i = 0; i < config->n_outputs; i++)
    {
        if (config->outputs[i]->xid == xid)
            return config->outputs[i];
    }

    return NULL;
}

XrrConfig *
xrr_config_new_current (XrrScreen *screen, GError **error)
{
    XrrConfig *config;
    int i;

    g_return_val_if_fail (screen != NULL, NULL);

    config = g_new0 (XrrConfig, 1);
    config->screen = screen;
    config->n_outputs = screen->n_outputs;
    config->outputs = g_new0 (XrrOutputInfo *, screen->n_outputs + 1);

    for (i = 0; i < screen->n_outputs; i++)
    {
        XrrOutput *output = screen->outputs[i];
        XrrOutputInfo *info = g_new0 (XrrOutputInfo, 1);

        info->output = output;
        info->xid = output->xid;
        info->crtc = None;
        info->name = g_strdup (output->name);
        info->display_name = get_edid_display_name (screen->dpy, output->xid);
        if (!info->display_name)
            info->display_name = g_strdup (output->name);

        info->connected = (output->info->connection == RR_Connected);
        info->rotation = XRR_ROTATION_0;

        if (output->info->npreferred > 0)
        {
            XrrMode *preferred = mode_by_id (screen, output->info->modes[0]);
            if (preferred)
            {
                info->preferred_width = preferred->width;
                info->preferred_height = preferred->height;
                info->preferred_rate = preferred->freq;
            }
        }

        if (info->preferred_width == 0 && output->n_modes > 0)
        {
            info->preferred_width = output->modes[0]->width;
            info->preferred_height = output->modes[0]->height;
            info->preferred_rate = output->modes[0]->freq;
        }

        config->outputs[i] = info;
    }

    /* Find the CRTC currently driving each output. */
    for (i = 0; i < screen->res->ncrtc; i++)
    {
        XRRCrtcInfo *crtc_info;
        int j;

        crtc_info = XRRGetCrtcInfo (screen->dpy, screen->res,
                                    screen->res->crtcs[i]);
        if (!crtc_info)
            continue;

        for (j = 0; j < crtc_info->noutput; j++)
        {
            XrrOutputInfo *info = find_info_by_xid (config, crtc_info->outputs[j]);

            if (!info || info->crtc != None)
                continue;

            info->crtc = screen->res->crtcs[i];
            info->active = (crtc_info->mode != None);
            info->x = crtc_info->x;
            info->y = crtc_info->y;
            info->rotation = crtc_info->rotation;

            if (crtc_info->mode != None)
            {
                XrrMode *mode = mode_by_id (screen, crtc_info->mode);

                /* Store the mode dimensions, not the CRTC dimensions: the
                 * latter are already rotated and rotation is carried
                 * separately. */
                if (mode)
                {
                    info->width = mode->width;
                    info->height = mode->height;
                    info->refresh_rate = mode->freq;
                }
                else
                {
                    info->width = crtc_info->width;
                    info->height = crtc_info->height;
                }
            }
        }

        XRRFreeCrtcInfo (crtc_info);
    }

    for (i = 0; i < config->n_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];

        if (info->width == 0 || info->height == 0)
        {
            info->width = info->preferred_width;
            info->height = info->preferred_height;
        }

        if (info->refresh_rate == 0 && info->output->n_modes > 0)
            info->refresh_rate = info->output->modes[0]->freq;
    }

    /* Primary output. */
    {
        RROutput primary = XRRGetOutputPrimary (screen->dpy, screen->root);
        int n_active = 0;
        RRCrtc shared_crtc = None;
        gboolean all_same_crtc = TRUE;

        if (primary != None)
        {
            XrrOutputInfo *info = find_info_by_xid (config, primary);
            if (info)
                info->primary = TRUE;
        }

        for (i = 0; i < config->n_outputs; i++)
        {
            XrrOutputInfo *info = config->outputs[i];

            if (!info->active)
                continue;

            n_active++;

            if (shared_crtc == None)
                shared_crtc = info->crtc;
            else if (shared_crtc != info->crtc)
                all_same_crtc = FALSE;
        }

        config->clone = (n_active > 1 && all_same_crtc);
    }

    return config;
}

void
xrr_config_free (XrrConfig *config)
{
    int i;

    if (!config)
        return;

    if (config->outputs)
    {
        for (i = 0; i < config->n_outputs; i++)
        {
            XrrOutputInfo *info = config->outputs[i];

            if (!info)
                continue;

            g_free (info->name);
            g_free (info->display_name);
            g_free (info);
        }

        g_free (config->outputs);
    }

    g_free (config);
}

XrrOutputInfo **
xrr_config_get_outputs (XrrConfig *config)
{
    g_return_val_if_fail (config != NULL, NULL);

    return config->outputs;
}

gboolean
xrr_config_get_clone (XrrConfig *config)
{
    g_return_val_if_fail (config != NULL, FALSE);

    return config->clone;
}

void
xrr_config_set_clone (XrrConfig *config, gboolean clone)
{
    g_return_if_fail (config != NULL);

    config->clone = clone;
}

void
xrr_config_sanitize (XrrConfig *config)
{
    int i;

    g_return_if_fail (config != NULL);

    for (i = 0; i < config->n_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];

        if (info->active && (info->width <= 0 || info->height <= 0))
            info->active = FALSE;

        if (info->active && !info->connected)
            info->active = FALSE;
    }
}

static void
compute_virtual_size (XrrConfig *config, int *width, int *height)
{
    int i;

    *width = 0;
    *height = 0;

    for (i = 0; i < config->n_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];

        if (info->active)
        {
            int w = info->width;
            int h = info->height;

            if (info->rotation & (XRR_ROTATION_90 | XRR_ROTATION_270))
            {
                w = info->height;
                h = info->width;
            }

            *width = MAX (*width, info->x + w);
            *height = MAX (*height, info->y + h);
        }
    }
}

gboolean
xrr_config_applicable (XrrConfig *config, XrrScreen *screen, GError **error)
{
    int width, height;

    g_return_val_if_fail (config != NULL, FALSE);
    g_return_val_if_fail (screen != NULL, FALSE);

    compute_virtual_size (config, &width, &height);

    if (width < screen->min_width || width > screen->max_width ||
        height < screen->min_height || height > screen->max_height)
    {
        set_error (error, XRR_ERROR_BOUNDS_ERROR,
                   "The requested screen size is outside the supported range");
        return FALSE;
    }

    return TRUE;
}

/* Finds the mode for an output info that matches its chosen size and the
 * closest refresh rate.  Returns NULL if no mode has the right size. */
static XrrMode *
find_mode_for_info (XrrOutputInfo *info)
{
    XrrMode **modes = info->output->modes;
    XrrMode *best = NULL;
    int best_diff = G_MAXINT;
    int i;

    for (i = 0; modes[i] != NULL; i++)
    {
        XrrMode *mode = modes[i];
        int diff;

        if (mode->width != (guint) info->width ||
            mode->height != (guint) info->height)
            continue;

        diff = ABS (mode->freq - info->refresh_rate);

        if (best == NULL || diff < best_diff)
        {
            best = mode;
            best_diff = diff;
        }
    }

    return best;
}

static gboolean
output_supports_crtc (XrrOutput *output, RRCrtc crtc)
{
    int i;

    for (i = 0; i < output->info->ncrtc; i++)
    {
        if (output->info->crtcs[i] == crtc)
            return TRUE;
    }

    return FALSE;
}

static gboolean
apply_crtc_config (XrrScreen *screen,
                   RRCrtc     crtc,
                   guint32    timestamp,
                   int        x,
                   int        y,
                   RRMode     mode,
                   Rotation   rotation,
                   RROutput  *outputs,
                   int        n_outputs,
                   GError   **error)
{
    Status status;

    status = XRRSetCrtcConfig (screen->dpy, screen->res, crtc, timestamp,
                               x, y, mode, rotation, outputs, n_outputs);

    if (status != RRSetConfigSuccess)
    {
        set_error (error, XRR_ERROR_RANDR_ERROR,
                   "Could not configure the requested monitor layout");
        return FALSE;
    }

    return TRUE;
}

static void
disable_crtc (XrrScreen *screen, RRCrtc crtc, guint32 timestamp)
{
    XRRCrtcInfo *info;

    info = XRRGetCrtcInfo (screen->dpy, screen->res, crtc);
    if (!info)
        return;

    if (info->mode != None || info->noutput > 0)
        XRRSetCrtcConfig (screen->dpy, screen->res, crtc, timestamp,
                          0, 0, None, RR_Rotate_0, NULL, 0);

    XRRFreeCrtcInfo (info);
}

/* The server refuses to shrink the framebuffer below the area currently
 * occupied by active CRTCs.  Only turn off the CRTCs that actually do not
 * fit the new size, so unrelated outputs are not needlessly blanked. */
static void
disable_crtcs_that_do_not_fit (XrrScreen *screen,
                               int        width,
                               int        height,
                               guint32    timestamp)
{
    int i;

    for (i = 0; i < screen->res->ncrtc; i++)
    {
        XRRCrtcInfo *info;

        info = XRRGetCrtcInfo (screen->dpy, screen->res,
                               screen->res->crtcs[i]);
        if (!info)
            continue;

        /* The CRTC width and height already include the rotation. */
        if (info->mode != None &&
            (info->x + info->width > width ||
             info->y + info->height > height))
        {
            XRRSetCrtcConfig (screen->dpy, screen->res, screen->res->crtcs[i],
                              timestamp, 0, 0, None, RR_Rotate_0, NULL, 0);
        }

        XRRFreeCrtcInfo (info);
    }
}

static void
set_primary_output (XrrConfig *config, XrrScreen *screen)
{
    int i;

    for (i = 0; i < config->n_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];

        if (info->primary && info->connected)
        {
            XRRSetOutputPrimary (screen->dpy, screen->root, info->xid);
            return;
        }
    }

    XRRSetOutputPrimary (screen->dpy, screen->root, None);
}

static gboolean
apply_clone (XrrConfig *config, XrrScreen *screen, guint32 timestamp, GError **error)
{
    XrrOutputInfo *first = NULL;
    XrrMode *mode;
    RRCrtc crtc = None;
    RROutput *outputs;
    int n_outputs = 0;
    int i, j;

    for (i = 0; i < config->n_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];

        if (info->active && info->connected)
        {
            if (!first)
                first = info;
            n_outputs++;
        }
    }

    if (!first || n_outputs == 0)
        return TRUE;

    for (i = 0; i < screen->res->ncrtc && crtc == None; i++)
    {
        RRCrtc candidate = screen->res->crtcs[i];
        gboolean supported = TRUE;

        for (j = 0; j < config->n_outputs; j++)
        {
            XrrOutputInfo *info = config->outputs[j];

            if (info->active && info->connected &&
                !output_supports_crtc (info->output, candidate))
            {
                supported = FALSE;
                break;
            }
        }

        if (supported)
            crtc = candidate;
    }

    if (crtc == None)
    {
        set_error (error, XRR_ERROR_CRTC_ASSIGNMENT,
                   "No CRTC can drive all selected outputs in clone mode");
        return FALSE;
    }

    mode = find_mode_for_info (first);
    if (!mode)
    {
        set_error (error, XRR_ERROR_RANDR_ERROR,
                   "The selected mode is not available for the output");
        return FALSE;
    }

    outputs = g_new0 (RROutput, n_outputs);
    n_outputs = 0;

    for (i = 0; i < config->n_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];

        if (info->active && info->connected)
            outputs[n_outputs++] = info->xid;
    }

    if (!apply_crtc_config (screen, crtc, timestamp,
                            first->x, first->y, mode->id, first->rotation,
                            outputs, n_outputs, error))
    {
        g_free (outputs);
        return FALSE;
    }

    g_free (outputs);

    for (i = 0; i < screen->res->ncrtc; i++)
    {
        if (screen->res->crtcs[i] != crtc)
            disable_crtc (screen, screen->res->crtcs[i], timestamp);
    }

    return TRUE;
}

static gboolean
apply_extended (XrrConfig *config, XrrScreen *screen, guint32 timestamp, GError **error)
{
    int ncrtc = screen->res->ncrtc;
    gboolean *used = g_new0 (gboolean, ncrtc);
    RRCrtc *assignment = g_new0 (RRCrtc, config->n_outputs);
    int i, j;
    gboolean ok = TRUE;

    /* First pass: keep each output on its current CRTC when possible. */
    for (i = 0; i < config->n_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];

        if (!info->active || !info->connected)
            continue;

        for (j = 0; j < ncrtc; j++)
        {
            if (screen->res->crtcs[j] == info->crtc &&
                !used[j] &&
                output_supports_crtc (info->output, screen->res->crtcs[j]))
            {
                used[j] = TRUE;
                assignment[i] = screen->res->crtcs[j];
                break;
            }
        }
    }

    /* Second pass: give the remaining outputs a free compatible CRTC. */
    for (i = 0; i < config->n_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];

        if (!info->active || !info->connected || assignment[i] != None)
            continue;

        for (j = 0; j < ncrtc; j++)
        {
            if (!used[j] &&
                output_supports_crtc (info->output, screen->res->crtcs[j]))
            {
                used[j] = TRUE;
                assignment[i] = screen->res->crtcs[j];
                break;
            }
        }

        if (assignment[i] == None)
        {
            set_error (error, XRR_ERROR_CRTC_ASSIGNMENT,
                       "Could not assign a CRTC to every enabled output");
            ok = FALSE;
            goto out;
        }
    }

    for (i = 0; i < config->n_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];
        XrrMode *mode;
        RROutput output;

        if (!info->active || !info->connected)
            continue;

        mode = find_mode_for_info (info);
        if (!mode)
        {
            set_error (error, XRR_ERROR_RANDR_ERROR,
                       "The selected mode is not available for the output");
            ok = FALSE;
            goto out;
        }

        output = info->xid;

        if (!apply_crtc_config (screen, assignment[i], timestamp,
                                info->x, info->y, mode->id, info->rotation,
                                &output, 1, error))
        {
            ok = FALSE;
            goto out;
        }
    }

    for (j = 0; j < ncrtc; j++)
    {
        if (!used[j])
            disable_crtc (screen, screen->res->crtcs[j], timestamp);
    }

out:
    g_free (assignment);
    g_free (used);

    return ok;
}

gboolean
xrr_config_apply_with_time (XrrConfig *config,
                           XrrScreen *screen,
                           guint32    timestamp,
                           GError   **error)
{
    int width, height;
    int old_width, old_height;

    g_return_val_if_fail (config != NULL, FALSE);
    g_return_val_if_fail (screen != NULL, FALSE);
    g_return_val_if_fail (screen->res != NULL, FALSE);

    compute_virtual_size (config, &width, &height);

    if (width == 0 || height == 0)
    {
        /* Nothing enabled; leave the screen size alone. */
        return TRUE;
    }

    if (width < screen->min_width || width > screen->max_width ||
        height < screen->min_height || height > screen->max_height)
    {
        set_error (error, XRR_ERROR_BOUNDS_ERROR,
                   "The requested screen size is outside the supported range");
        return FALSE;
    }

    old_width = DisplayWidth (screen->dpy, screen->screen_num);
    old_height = DisplayHeight (screen->dpy, screen->screen_num);

    if (width != old_width || height != old_height)
    {
        int mm_width = DisplayWidthMM (screen->dpy, screen->screen_num);
        int mm_height = DisplayHeightMM (screen->dpy, screen->screen_num);

        if (width < old_width || height < old_height)
        {
            disable_crtcs_that_do_not_fit (screen, width, height, timestamp);
            XSync (screen->dpy, False);
        }

        if (old_width > 0)
            mm_width = (int) ((double) mm_width * width / old_width + 0.5);
        if (old_height > 0)
            mm_height = (int) ((double) mm_height * height / old_height + 0.5);

        XRRSetScreenSize (screen->dpy, screen->root, width, height,
                          mm_width, mm_height);

        XSync (screen->dpy, False);
    }

    if (!(config->clone ? apply_clone (config, screen, timestamp, error)
                        : apply_extended (config, screen, timestamp, error)))
        return FALSE;

    set_primary_output (config, screen);

    XSync (screen->dpy, False);

    return TRUE;
}

char *
xrr_output_info_get_name (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, NULL);

    return info->name;
}

gboolean
xrr_output_info_is_connected (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, FALSE);

    return info->connected;
}

gboolean
xrr_output_info_is_active (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, FALSE);

    return info->active;
}

void
xrr_output_info_set_active (XrrOutputInfo *info, gboolean active)
{
    g_return_if_fail (info != NULL);

    info->active = active;
}

void
xrr_output_info_get_geometry (XrrOutputInfo *info,
                             int *x, int *y, int *width, int *height)
{
    g_return_if_fail (info != NULL);

    if (x)
        *x = info->x;
    if (y)
        *y = info->y;
    if (width)
        *width = info->width;
    if (height)
        *height = info->height;
}

void
xrr_output_info_set_geometry (XrrOutputInfo *info,
                             int x, int y, int width, int height)
{
    g_return_if_fail (info != NULL);

    info->x = x;
    info->y = y;
    info->width = width;
    info->height = height;
}

int
xrr_output_info_get_refresh_rate (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, 0);

    return info->refresh_rate;
}

void
xrr_output_info_set_refresh_rate (XrrOutputInfo *info, int rate)
{
    g_return_if_fail (info != NULL);

    info->refresh_rate = rate;
}

XrrRotation
xrr_output_info_get_rotation (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, XRR_ROTATION_0);

    return info->rotation;
}

void
xrr_output_info_set_rotation (XrrOutputInfo *info, XrrRotation rotation)
{
    g_return_if_fail (info != NULL);

    info->rotation = rotation;
}

char *
xrr_output_info_get_display_name (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, NULL);

    return info->display_name;
}

gboolean
xrr_output_info_get_primary (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, FALSE);

    return info->primary;
}

void
xrr_output_info_set_primary (XrrOutputInfo *info, gboolean primary)
{
    g_return_if_fail (info != NULL);

    info->primary = primary;
}

int
xrr_output_info_get_preferred_width (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, 0);

    return info->preferred_width;
}

int
xrr_output_info_get_preferred_height (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, 0);

    return info->preferred_height;
}

int
xrr_output_info_get_preferred_refresh_rate (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, 0);

    return info->preferred_rate;
}

gpointer
xrr_output_info_get_grab_info (XrrOutputInfo *info)
{
    g_return_val_if_fail (info != NULL, NULL);

    return info->grab_info;
}

void
xrr_output_info_set_grab_info (XrrOutputInfo *info, gpointer grab_info)
{
    g_return_if_fail (info != NULL);

    info->grab_info = grab_info;
}

#define LABEL_WINDOW_EDGE_THICKNESS 2
#define LABEL_WINDOW_PADDING 12

static gboolean
label_window_draw_cb (GtkWidget *widget, cairo_t *cr, gpointer data)
{
    GdkRGBA *color;
    GtkAllocation allocation;

    color = g_object_get_data (G_OBJECT (widget), "color");
    gtk_widget_get_allocation (widget, &allocation);

    cairo_set_source_rgb (cr, 0, 0, 0);
    cairo_rectangle (cr,
                     LABEL_WINDOW_EDGE_THICKNESS / 2.0,
                     LABEL_WINDOW_EDGE_THICKNESS / 2.0,
                     allocation.width - LABEL_WINDOW_EDGE_THICKNESS,
                     allocation.height - LABEL_WINDOW_EDGE_THICKNESS);
    cairo_set_line_width (cr, LABEL_WINDOW_EDGE_THICKNESS);
    cairo_stroke (cr);

    gdk_cairo_set_source_rgba (cr, color);
    cairo_rectangle (cr,
                     LABEL_WINDOW_EDGE_THICKNESS,
                     LABEL_WINDOW_EDGE_THICKNESS,
                     allocation.width - LABEL_WINDOW_EDGE_THICKNESS * 2,
                     allocation.height - LABEL_WINDOW_EDGE_THICKNESS * 2);
    cairo_fill (cr);

    return FALSE;
}

static void
position_label_window (GtkWidget *window, int x, int y)
{
    GdkDisplay *display = gdk_screen_get_display (gdk_screen_get_default ());
    GdkMonitor *monitor = gdk_display_get_monitor_at_point (display, x, y);

    if (monitor)
    {
        GdkRectangle workarea;

        gdk_monitor_get_workarea (monitor, &workarea);
        gtk_window_move (GTK_WINDOW (window), workarea.x, workarea.y);
    }
    else
    {
        gtk_window_move (GTK_WINDOW (window), x, y);
    }
}

static GtkWidget *
create_label_window (XrrLabeler    *labeler,
                     XrrOutputInfo *info,
                     GdkRGBA       *color)
{
    GtkWidget *window;
    GtkWidget *label;
    GtkCssProvider *provider;
    char *str;
    int x, y;

    window = gtk_window_new (GTK_WINDOW_POPUP);
    gtk_widget_set_app_paintable (window, TRUE);
    gtk_container_set_border_width (GTK_CONTAINER (window),
                                    LABEL_WINDOW_PADDING + LABEL_WINDOW_EDGE_THICKNESS);
    gtk_window_set_decorated (GTK_WINDOW (window), FALSE);
    gtk_window_set_accept_focus (GTK_WINDOW (window), FALSE);
    gtk_window_set_focus_on_map (GTK_WINDOW (window), FALSE);
    gtk_window_set_skip_taskbar_hint (GTK_WINDOW (window), TRUE);
    gtk_window_set_skip_pager_hint (GTK_WINDOW (window), TRUE);
    gtk_window_set_keep_above (GTK_WINDOW (window), TRUE);
    gtk_window_set_type_hint (GTK_WINDOW (window),
                              GDK_WINDOW_TYPE_HINT_NOTIFICATION);

    g_object_set_data (G_OBJECT (window), "color", color);
    g_signal_connect (window, "draw", G_CALLBACK (label_window_draw_cb), labeler);

    if (xrr_config_get_clone (labeler->config))
    {
        /* Translators: this is the feature where what you see on your laptop's
         * screen is the same as your external monitor. */
        str = g_strdup_printf ("<b>%s</b>", _("Mirror Screens"));
    }
    else
    {
        str = g_strdup_printf ("<b>%s</b>\n<small>%s</small>",
                               xrr_output_info_get_display_name (info),
                               xrr_output_info_get_name (info));
    }

    label = gtk_label_new (NULL);
    gtk_label_set_markup (GTK_LABEL (label), str);
    g_free (str);

    provider = gtk_css_provider_new ();
    gtk_css_provider_load_from_data (provider, "* { color: black; }", -1, NULL);
    gtk_style_context_add_provider (gtk_widget_get_style_context (label),
                                    GTK_STYLE_PROVIDER (provider),
                                    GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref (provider);

    gtk_container_add (GTK_CONTAINER (window), label);

    xrr_output_info_get_geometry (info, &x, &y, NULL, NULL);
    position_label_window (window, x, y);

    gtk_widget_show_all (window);

    return window;
}

static void
make_palette (XrrLabeler *labeler)
{
    double start_hue = 0.0;
    double end_hue = 2.0 / 3.0;
    int i;

    labeler->num_outputs = labeler->config->n_outputs;
    labeler->palette = g_new (GdkRGBA, labeler->num_outputs);

    for (i = 0; i < labeler->num_outputs; i++)
    {
        double h, r, g, b;

        h = start_hue + (end_hue - start_hue) / labeler->num_outputs * i;

        gtk_hsv_to_rgb (h, 1.0 / 3.0, 1.0, &r, &g, &b);

        labeler->palette[i].red = r;
        labeler->palette[i].green = g;
        labeler->palette[i].blue = b;
        labeler->palette[i].alpha = 1.0;
    }
}

XrrLabeler *
xrr_labeler_new (XrrConfig *config)
{
    XrrLabeler *labeler;
    gboolean created_window_for_clone = FALSE;
    int i;

    g_return_val_if_fail (config != NULL, NULL);

    labeler = g_new0 (XrrLabeler, 1);
    labeler->config = config;

    make_palette (labeler);

    labeler->windows = g_new0 (GtkWidget *, labeler->num_outputs);

    for (i = 0; i < labeler->num_outputs; i++)
    {
        XrrOutputInfo *info = config->outputs[i];

        if (created_window_for_clone || !xrr_output_info_is_active (info))
            continue;

        labeler->windows[i] = create_label_window (labeler, info,
                                                   labeler->palette + i);

        if (xrr_config_get_clone (config))
            created_window_for_clone = TRUE;
    }

    return labeler;
}

void
xrr_labeler_free (XrrLabeler *labeler)
{
    if (!labeler)
        return;

    xrr_labeler_hide (labeler);

    g_free (labeler->palette);
    g_free (labeler);
}

void
xrr_labeler_hide (XrrLabeler *labeler)
{
    int i;

    g_return_if_fail (labeler != NULL);

    if (!labeler->windows)
        return;

    for (i = 0; i < labeler->num_outputs; i++)
    {
        if (labeler->windows[i])
            gtk_widget_destroy (labeler->windows[i]);
    }

    g_free (labeler->windows);
    labeler->windows = NULL;
}

void
xrr_labeler_get_rgba_for_output (XrrLabeler    *labeler,
                                 XrrOutputInfo *info,
                                 GdkRGBA       *color)
{
    int i;

    g_return_if_fail (labeler != NULL);
    g_return_if_fail (info != NULL);
    g_return_if_fail (color != NULL);

    for (i = 0; i < labeler->num_outputs; i++)
    {
        if (labeler->config->outputs[i] == info)
        {
            *color = labeler->palette[i];
            return;
        }
    }

    color->red = 1.0;
    color->green = 0.0;
    color->blue = 1.0;
    color->alpha = 1.0;
}
