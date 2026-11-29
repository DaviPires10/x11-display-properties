/* Monitor Settings. A preference panel for configuring monitors
 *
 * Copyright (C) 2007, 2008  Red Hat, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * Author: Soren Sandmann <sandmann@redhat.com>
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif
#include <string.h>
#include <sys/wait.h>

#include <gtk/gtk.h>
#include "scrollarea.h"
#include "rr.h"
#include <gdk/gdkx.h>
#include <X11/Xlib.h>
#include <glib/gi18n.h>
#include <gio/gio.h>

typedef struct App App;
typedef struct GrabInfo GrabInfo;

struct App
{
    XrrScreen       *screen;
    XrrConfig  *current_configuration;
    XrrLabeler *labeler;
    XrrOutputInfo         *current_output;

    GtkApplication *application;
    GdkScreen      *gdk_screen;
    gulong          monitors_changed_id;
    guint           refresh_idle_id;

    GtkWidget	   *dialog;
    GtkWidget      *current_monitor_event_box;
    GtkWidget      *current_monitor_label;
    GtkWidget      *monitor_on_radio;
    GtkWidget      *monitor_off_radio;
    GtkListStore   *resolution_store;
    GtkWidget	   *resolution_combo;
    GtkWidget	   *refresh_combo;
    GtkWidget	   *rotation_combo;
    GtkWidget	   *clone_checkbox;
    GtkWidget      *primary_button;

    /* We store the event timestamp when the Apply button is clicked */
    GtkWidget      *apply_button;
    guint32         apply_button_clicked_timestamp;

    GtkWidget      *area;
    gboolean	    ignore_gui_changes;
    gboolean        initial_config_done;
};

static void rebuild_gui (App *app);
static void on_clone_changed (GtkWidget *box, gpointer data);
static void on_rate_changed (GtkComboBox *box, gpointer data);
static gboolean output_overlaps (XrrOutputInfo *output, XrrConfig *config);
static void select_current_output_from_dialog_position (App *app);
static void monitor_on_off_toggled_cb (GtkToggleButton *toggle, gpointer data);
static void on_screen_changed (XrrScreen *scr, gpointer data);

static void
on_dialog_destroy (GtkWidget *widget, gpointer data)
{
    App *app = g_object_get_data (G_OBJECT (widget), "app");

    if (!app)
        return;

    if (app->application)
        g_object_set_data (G_OBJECT (app->application), "app", NULL);

    if (app->gdk_screen && app->monitors_changed_id)
        g_signal_handler_disconnect (app->gdk_screen, app->monitors_changed_id);
    if (app->refresh_idle_id)
        g_source_remove (app->refresh_idle_id);

    if (app->labeler)
        xrr_labeler_free (app->labeler);
    if (app->current_configuration)
        xrr_config_free (app->current_configuration);
    if (app->screen)
        xrr_screen_free (app->screen);

    g_free (app);
}

static void
error_message (App *app, const char *primary_text, const char *secondary_text)
{
    GtkWidget *dialog;

    dialog = gtk_message_dialog_new ((app && app->dialog) ? GTK_WINDOW (app->dialog) : NULL,
				     GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
				     GTK_MESSAGE_ERROR,
				     GTK_BUTTONS_CLOSE,
				     "%s", primary_text);

    if (secondary_text)
	gtk_message_dialog_format_secondary_text (GTK_MESSAGE_DIALOG (dialog), "%s", secondary_text);

    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);
}

static gboolean
do_free (gpointer data)
{
    g_free (data);
    return FALSE;
}

static gchar *
idle_free (gchar *s)
{
    g_idle_add (do_free, s);

    return s;
}

static char *
get_saved_config_path (void)
{
    return g_build_filename (g_get_user_config_dir (),
                             "x11-display-properties",
                             "monitors.xml",
                             NULL);
}

static const char *
lookup_attribute (const char **names, const char **values, const char *name)
{
    int i;

    for (i = 0; names[i]; i++)
    {
        if (strcmp (names[i], name) == 0)
            return values[i];
    }

    return NULL;
}

static XrrOutputInfo *
find_output_by_name (App *app, const char *name)
{
    XrrOutputInfo **outputs = xrr_config_get_outputs (app->current_configuration);
    int i;

    if (!name)
        return NULL;

    for (i = 0; outputs[i]; i++)
    {
        if (g_strcmp0 (xrr_output_info_get_name (outputs[i]), name) == 0)
            return outputs[i];
    }

    return NULL;
}

static void
saved_config_start_element (GMarkupParseContext *context,
                            const gchar         *element_name,
                            const gchar        **attribute_names,
                            const gchar        **attribute_values,
                            gpointer             user_data,
                            GError             **error)
{
    App *app = user_data;
    XrrOutputInfo *info;
    const char *name;
    const char *model;
    const char *value;

    if (strcmp (element_name, "monitor") != 0)
        return;

    name = lookup_attribute (attribute_names, attribute_values, "name");
    info = find_output_by_name (app, name);

    if (!info || !xrr_output_info_is_connected (info))
        return;

    model = lookup_attribute (attribute_names, attribute_values, "model");
    if (model && g_strcmp0 (model, xrr_output_info_get_display_name (info)) != 0)
        return;

    value = lookup_attribute (attribute_names, attribute_values, "x");
    {
        int x = value ? atoi (value) : 0;
        int y = 0;
        int width = xrr_output_info_get_preferred_width (info);
        int height = xrr_output_info_get_preferred_height (info);
        XrrRotation rotation = XRR_ROTATION_0;

        value = lookup_attribute (attribute_names, attribute_values, "y");
        if (value)
            y = atoi (value);

        value = lookup_attribute (attribute_names, attribute_values, "width");
        if (value)
            width = atoi (value);

        value = lookup_attribute (attribute_names, attribute_values, "height");
        if (value)
            height = atoi (value);

        value = lookup_attribute (attribute_names, attribute_values, "rotation");
        if (value)
            rotation = (XrrRotation) atoi (value);

        if (width > 0 && height > 0)
            xrr_output_info_set_geometry (info, x, y, width, height);

        xrr_output_info_set_rotation (info, rotation);

        value = lookup_attribute (attribute_names, attribute_values, "rate");
        if (value)
            xrr_output_info_set_refresh_rate (info, atoi (value));

        value = lookup_attribute (attribute_names, attribute_values, "primary");
        if (value)
            xrr_output_info_set_primary (info, strcmp (value, "true") == 0);

        value = lookup_attribute (attribute_names, attribute_values, "active");
        if (value)
            xrr_output_info_set_active (info, strcmp (value, "true") == 0);
    }
}

static void
load_saved_configuration (App *app)
{
    static const GMarkupParser parser = {
        saved_config_start_element, NULL, NULL, NULL, NULL
    };
    GMarkupParseContext *context;
    char *path = get_saved_config_path ();
    char *contents = NULL;
    gsize length;

    if (!g_file_get_contents (path, &contents, &length, NULL))
    {
        g_free (path);
        return;
    }

    context = g_markup_parse_context_new (&parser, 0, app, NULL);
    g_markup_parse_context_parse (context, contents, length, NULL);
    g_markup_parse_context_free (context);

    g_free (contents);
    g_free (path);
}

static gboolean
output_in_config (XrrConfig *config, const char *name)
{
    XrrOutputInfo **outputs;
    int i;

    if (!config)
        return FALSE;

    outputs = xrr_config_get_outputs (config);
    for (i = 0; outputs[i]; i++)
    {
        if (g_strcmp0 (xrr_output_info_get_name (outputs[i]), name) == 0)
            return TRUE;
    }

    return FALSE;
}

static void
enable_new_outputs (App *app, XrrConfig *previous)
{
    XrrOutputInfo **outputs = xrr_config_get_outputs (app->current_configuration);
    int right = 0;
    int i;

    for (i = 0; outputs[i]; i++)
    {
        int x, y, width, height;

        if (!xrr_output_info_is_active (outputs[i]))
            continue;

        xrr_output_info_get_geometry (outputs[i], &x, &y, &width, &height);
        right = MAX (right, x + width);
    }

    for (i = 0; outputs[i]; i++)
    {
        int width, height, rate;

        if (!xrr_output_info_is_connected (outputs[i]) ||
            xrr_output_info_is_active (outputs[i]) ||
            output_in_config (previous, xrr_output_info_get_name (outputs[i])))
            continue;

        width = xrr_output_info_get_preferred_width (outputs[i]);
        height = xrr_output_info_get_preferred_height (outputs[i]);

        if (width <= 0 || height <= 0)
            continue;

        xrr_output_info_set_active (outputs[i], TRUE);
        xrr_output_info_set_geometry (outputs[i], right, 0, width, height);

        rate = xrr_output_info_get_preferred_refresh_rate (outputs[i]);
        if (rate > 0)
            xrr_output_info_set_refresh_rate (outputs[i], rate);

        right += width;
    }
}

static void
save_configuration (App *app)
{
    XrrOutputInfo **outputs = xrr_config_get_outputs (app->current_configuration);
    GString *xml;
    char *path;
    char *directory;
    int i;

    xml = g_string_new ("<?xml version=\"1.0\"?>\n<monitors>\n");

    for (i = 0; outputs[i]; i++)
    {
        XrrOutputInfo *info = outputs[i];
        char *name;
        char *model;
        int x, y, width, height;

        if (!xrr_output_info_is_connected (info))
            continue;

        name = g_markup_escape_text (xrr_output_info_get_name (info), -1);
        model = g_markup_escape_text (xrr_output_info_get_display_name (info), -1);
        xrr_output_info_get_geometry (info, &x, &y, &width, &height);

        g_string_append_printf (xml,
            "  <monitor name=\"%s\" model=\"%s\" x=\"%d\" y=\"%d\" "
            "width=\"%d\" height=\"%d\" rate=\"%d\" rotation=\"%d\" "
            "primary=\"%s\" active=\"%s\"/>\n",
            name, model, x, y, width, height,
            xrr_output_info_get_refresh_rate (info),
            (int) xrr_output_info_get_rotation (info),
            xrr_output_info_get_primary (info) ? "true" : "false",
            xrr_output_info_is_active (info) ? "true" : "false");

        g_free (model);
        g_free (name);
    }

    g_string_append (xml, "</monitors>\n");

    path = get_saved_config_path ();
    directory = g_path_get_dirname (path);
    g_mkdir_with_parents (directory, 0700);
    g_file_set_contents (path, xml->str, xml->len, NULL);

    g_free (directory);
    g_free (path);
    g_string_free (xml, TRUE);
}

static gboolean
on_monitors_changed_idle (gpointer data)
{
	App *app = data;

	app->refresh_idle_id = 0;

	xrr_screen_refresh (app->screen, NULL);
	on_screen_changed (app->screen, app);

	return G_SOURCE_REMOVE;
}

static void
on_monitors_changed (GdkScreen *screen, gpointer data)
{
	App *app = data;

	/* Coalesce the burst of RandR events emitted by an apply into a single
	 * refresh, and do it after the current event handling completes. */
	if (app->refresh_idle_id == 0)
		app->refresh_idle_id = g_idle_add (on_monitors_changed_idle, app);
}

static void
on_screen_changed (XrrScreen *scr,
		   gpointer data)
{
    XrrConfig *previous;
    XrrConfig *current;
    App *app = data;

    previous = app->current_configuration;
    current = xrr_config_new_current (app->screen, NULL);

    app->current_configuration = current;
    app->current_output = NULL;

    if (!app->initial_config_done)
    {
	load_saved_configuration (app);
	app->initial_config_done = TRUE;
    }
    else
    {
	enable_new_outputs (app, previous);
    }

    if (previous)
	xrr_config_free (previous);

    if (app->labeler) {
	xrr_labeler_hide (app->labeler);
	xrr_labeler_free (app->labeler);
    }

    app->labeler = xrr_labeler_new (app->current_configuration);

    select_current_output_from_dialog_position (app);
}

static void
on_viewport_changed (FooScrollArea *scroll_area,
		     GdkRectangle  *old_viewport,
		     GdkRectangle  *new_viewport)
{
    foo_scroll_area_set_size (scroll_area,
			      new_viewport->width,
			      new_viewport->height);

    foo_scroll_area_invalidate (scroll_area);
}

static void
layout_set_font (PangoLayout *layout, const char *font)
{
    PangoFontDescription *desc =
	pango_font_description_from_string (font);

    if (desc)
    {
	pango_layout_set_font_description (layout, desc);

	pango_font_description_free (desc);
    }
}

static void
clear_combo (GtkWidget *widget)
{
    GtkComboBox *box = GTK_COMBO_BOX (widget);
    GtkTreeModel *model = gtk_combo_box_get_model (box);
    GtkListStore *store = GTK_LIST_STORE (model);

    gtk_list_store_clear (store);
}

typedef struct
{
    const char *text;
    gboolean found;
    GtkTreeIter iter;
} ForeachInfo;

static gboolean
foreach (GtkTreeModel *model,
	 GtkTreePath *path,
	 GtkTreeIter *iter,
	 gpointer data)
{
    ForeachInfo *info = data;
    char *text = NULL;

    gtk_tree_model_get (model, iter, 0, &text, -1);

    g_assert (text != NULL);

    if (strcmp (info->text, text) == 0)
    {
	info->found = TRUE;
	info->iter = *iter;
	return TRUE;
    }

    return FALSE;
}

static void
add_key (GtkWidget       *widget,
         const char      *text,
         guint            width,
         guint            height,
         int              rate,
         XrrRotation   rotation)
{
    ForeachInfo info;
    GtkComboBox *box = GTK_COMBO_BOX (widget);
    GtkTreeModel *model = gtk_combo_box_get_model (box);
    GtkListStore *store = GTK_LIST_STORE (model);

    info.text = text;
    info.found = FALSE;

    gtk_tree_model_foreach (model, foreach, &info);

    if (!info.found)
    {
        GtkTreeIter iter;
        gtk_list_store_insert_with_values (store, &iter, -1,
                                           0, text,
                                           1, width,
                                           2, height,
                                           3, rate,
                                           4, width * height,
                                           5, rotation,
                                           -1);
    }
}

static gboolean
combo_select (GtkWidget *widget, const char *text)
{
    GtkComboBox *box = GTK_COMBO_BOX (widget);
    GtkTreeModel *model = gtk_combo_box_get_model (box);
    ForeachInfo info;

    info.text = text;
    info.found = FALSE;

    gtk_tree_model_foreach (model, foreach, &info);

    if (!info.found)
	return FALSE;

    gtk_combo_box_set_active_iter (box, &info.iter);
    return TRUE;
}

static XrrMode **
get_current_modes (App *app)
{
    XrrOutput *output;

    if (xrr_config_get_clone (app->current_configuration))
    {
	return xrr_screen_list_clone_modes (app->screen);
    }
    else
    {
	if (!app->current_output)
	    return NULL;

	output = xrr_screen_get_output_by_name (app->screen,
	    xrr_output_info_get_name (app->current_output));

	if (!output)
	    return NULL;

	return xrr_output_list_modes (output);
    }
}

static void
rebuild_rotation_combo (App *app)
{
    typedef struct
    {
	XrrRotation	rotation;
	const char *	name;
    } RotationInfo;
    static const RotationInfo rotations[] = {
	{ XRR_ROTATION_0, N_("Normal") },
	{ XRR_ROTATION_90, N_("Left") },
	{ XRR_ROTATION_270, N_("Right") },
	{ XRR_ROTATION_180, N_("Upside Down") },
    };
    const char *selection;
    XrrRotation current;
    unsigned int i;

    clear_combo (app->rotation_combo);

    gtk_widget_set_sensitive (app->rotation_combo,
                              app->current_output && xrr_output_info_is_active (app->current_output));

    if (!app->current_output)
	return;

    current = xrr_output_info_get_rotation (app->current_output);

    selection = NULL;
    for (i = 0; i < G_N_ELEMENTS (rotations); ++i)
    {
	const RotationInfo *info = &(rotations[i]);

	xrr_output_info_set_rotation (app->current_output, info->rotation);

	if (xrr_config_applicable (app->current_configuration, app->screen, NULL))
	{
 	    add_key (app->rotation_combo, _(info->name), 0, 0, 0, info->rotation);

	    if (info->rotation == current)
		selection = _(info->name);
	}
    }

    xrr_output_info_set_rotation (app->current_output, current);

    if (!(selection && combo_select (app->rotation_combo, selection)))
	combo_select (app->rotation_combo, _("Normal"));
}

static char *
make_rate_string (int hz)
{
    return g_strdup_printf (_("%d Hz"), hz);
}

static void
rebuild_rate_combo (App *app)
{
    XrrMode **modes;
    int best;
    int i;

    clear_combo (app->refresh_combo);

    gtk_widget_set_sensitive (
	app->refresh_combo, app->current_output && xrr_output_info_is_active (app->current_output));

    if (!app->current_output
        || !(modes = get_current_modes (app)))
	return;

    best = -1;
    for (i = 0; modes[i] != NULL; ++i)
    {
        XrrMode *mode = modes[i];
        guint width;
        guint height;
        int rate;
        int output_width;
        int output_height;

        xrr_output_info_get_geometry (app->current_output, NULL, NULL,
                                          &output_width,
                                          &output_height);

        width  = xrr_mode_get_width (mode);
        height = xrr_mode_get_height (mode);
        rate   = xrr_mode_get_freq (mode);

        if ((width  == (guint) output_width) &&
            (height == (guint) output_height))
        {
            add_key (app->refresh_combo,
                     idle_free (make_rate_string (rate)),
                     0, 0, rate, -1);

            if (rate > best)
                best = rate;
        }
    }

    if (!combo_select (app->refresh_combo, idle_free (make_rate_string (xrr_output_info_get_refresh_rate (app->current_output)))))
	combo_select (app->refresh_combo, idle_free (make_rate_string (best)));
}

static int
count_active_outputs (App *app)
{
    int i, count = 0;
    XrrOutputInfo **outputs = xrr_config_get_outputs (app->current_configuration);

    for (i = 0; outputs[i] != NULL; ++i)
    {
	if (xrr_output_info_is_active (outputs[i]))
	    count++;
    }

    return count;
}

static gboolean
get_clone_size (XrrScreen *screen,
                guint        *width,
                guint        *height)
{
    XrrMode **modes = xrr_screen_list_clone_modes (screen);
    guint best_w = 0;
    guint best_h = 0;
    guint i;

    for (i = 0; modes[i] != NULL; ++i) {
        XrrMode *mode = modes[i];
        guint w, h;

        w = xrr_mode_get_width (mode);
        h = xrr_mode_get_height (mode);

        if (w * h > best_w * best_h) {
            best_w = w;
            best_h = h;
        }
    }

    if (best_w > 0 && best_h > 0) {
        if (width)
            *width = best_w;
        if (height)
            *height = best_h;

        return TRUE;
    }

    return FALSE;
}

static gboolean
output_info_supports_mode (App              *app,
                           XrrOutputInfo *info,
                           guint             width,
                           guint             height)
{
    XrrOutput *output;
    XrrMode **modes;
    guint i;

    if (!xrr_output_info_is_connected (info))
        return FALSE;

    output = xrr_screen_get_output_by_name (app->screen, xrr_output_info_get_name (info));
    if (!output)
        return FALSE;

    modes = xrr_output_list_modes (output);

    for (i = 0; modes[i]; i++) {
        if ((xrr_mode_get_width  (modes[i]) == width) &&
            (xrr_mode_get_height (modes[i]) == height))
        {
            return TRUE;
        }
    }

    return FALSE;
}

/* Computes whether "Mirror Screens" (clone mode) is supported based on these criteria:
 *
 * 1. There is an available size for cloning.
 *
 * 2. There are 2 or more connected outputs that support that size.
 */
static gboolean
mirror_screens_is_supported (App *app)
{
    guint clone_width;
    guint clone_height;
    gboolean have_clone_size;
    gboolean mirror_is_supported;

    mirror_is_supported = FALSE;

    have_clone_size = get_clone_size (app->screen, &clone_width, &clone_height);

    if (have_clone_size) {
	guint i;
	guint num_outputs_with_clone_size = 0;
	XrrOutputInfo **outputs = xrr_config_get_outputs (app->current_configuration);

	for (i = 0; outputs[i] != NULL; i++)
	{
	    /* We count the connected outputs that support the clone size.  It
	     * doesn't matter if those outputs aren't actually On currently; we
	     * will turn them on in on_clone_changed().
	     */
	    if (xrr_output_info_is_connected (outputs[i]) &&
                output_info_supports_mode (app, outputs[i], clone_width, clone_height))
            {
		num_outputs_with_clone_size++;
            }
	}

	if (num_outputs_with_clone_size >= 2)
	    mirror_is_supported = TRUE;
    }

    return mirror_is_supported;
}

static void
rebuild_mirror_screens (App *app)
{
    gboolean mirror_is_active;
    gboolean mirror_is_supported;

    g_signal_handlers_block_by_func (app->clone_checkbox, G_CALLBACK (on_clone_changed), app);

    mirror_is_active = app->current_configuration && xrr_config_get_clone (app->current_configuration);

    /* If mirror_is_active, then it *must* be possible to turn mirroring off */
    mirror_is_supported = mirror_is_active || mirror_screens_is_supported (app);

    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (app->clone_checkbox), mirror_is_active);
    gtk_widget_set_sensitive (app->clone_checkbox, mirror_is_supported);

    g_signal_handlers_unblock_by_func (app->clone_checkbox, G_CALLBACK (on_clone_changed), app);
}

static void
set_override_color (GtkWidget  *widget,
                    const char *style,
                    GdkRGBA    *rgba)
{
  gchar          *css;
  GtkCssProvider *provider;

  provider = gtk_css_provider_new ();

  css = g_strdup_printf ("* { %s: %s;}",
                         style,
                         gdk_rgba_to_string (rgba));
  gtk_css_provider_load_from_data (provider, css, -1, NULL);
  g_free (css);

  gtk_style_context_add_provider (gtk_widget_get_style_context (widget),
                                  GTK_STYLE_PROVIDER (provider),
                                  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref (provider);
}

static void
rebuild_current_monitor_label (App *app)
{
	char *str, *tmp;
	GdkRGBA color;
	gboolean use_color;

	if (app->current_output)
	{
	    if (xrr_config_get_clone (app->current_configuration))
		tmp = g_strdup (_("Mirror Screens"));
	    else
		tmp = g_strdup_printf (_("Monitor: %s"), xrr_output_info_get_display_name (app->current_output));

	    str = g_strdup_printf ("<b>%s</b>", tmp);
	    xrr_labeler_get_rgba_for_output (app->labeler, app->current_output, &color);
	    use_color = TRUE;
	    g_free (tmp);
	}
	else
	{
	    str = g_strdup_printf ("<b>%s</b>", _("Monitor"));
	    use_color = FALSE;
	}

	gtk_label_set_markup (GTK_LABEL (app->current_monitor_label), str);
	g_free (str);

	if (use_color)
	{
	    GdkRGBA black = { 0, 0, 0, 1.0 };

	    set_override_color (app->current_monitor_event_box, "background-color", &color);
	    set_override_color (app->current_monitor_label, "color", &black);
	}

	gtk_event_box_set_visible_window (GTK_EVENT_BOX (app->current_monitor_event_box), use_color);
}

static void
rebuild_on_off_radios (App *app)
{
    gboolean sensitive;
    gboolean on_active;
    gboolean off_active;

    g_signal_handlers_block_by_func (app->monitor_on_radio, G_CALLBACK (monitor_on_off_toggled_cb), app);
    g_signal_handlers_block_by_func (app->monitor_off_radio, G_CALLBACK (monitor_on_off_toggled_cb), app);

    sensitive = FALSE;
    on_active = FALSE;
    off_active = FALSE;

    if (!xrr_config_get_clone (app->current_configuration) && app->current_output)
    {
	if (count_active_outputs (app) > 1 || !xrr_output_info_is_active (app->current_output))
	    sensitive = TRUE;
	else
	    sensitive = FALSE;

	on_active = xrr_output_info_is_active (app->current_output);
	off_active = !on_active;
    }

    gtk_widget_set_sensitive (app->monitor_on_radio, sensitive);
    gtk_widget_set_sensitive (app->monitor_off_radio, sensitive);

    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (app->monitor_on_radio), on_active);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (app->monitor_off_radio), off_active);

    g_signal_handlers_unblock_by_func (app->monitor_on_radio, G_CALLBACK (monitor_on_off_toggled_cb), app);
    g_signal_handlers_unblock_by_func (app->monitor_off_radio, G_CALLBACK (monitor_on_off_toggled_cb), app);
}

static char *
make_resolution_string (guint width,
                        guint height)
{
    return g_strdup_printf (_("%u x %u"), width, height);
}

static void
find_best_mode (XrrMode **modes,
                guint       *out_width,
                guint       *out_height)
{
    guint i;

    *out_width = 0;
    *out_height = 0;

    for (i = 0; modes[i] != NULL; i++)
    {
        guint w, h;

        w = xrr_mode_get_width (modes[i]);
        h = xrr_mode_get_height (modes[i]);

        if ((w * h) > ((*out_width) * (*out_height)))
        {
            *out_width = w;
            *out_height = h;
        }
    }
}

static void
rebuild_resolution_combo (App *app)
{
    guint i;
    XrrMode **modes;
    const char *current;
    int output_width, output_height;

    clear_combo (app->resolution_combo);

    if (!(modes = get_current_modes (app))
	|| !app->current_output
	|| !xrr_output_info_is_active (app->current_output))
    {
	gtk_widget_set_sensitive (app->resolution_combo, FALSE);
	return;
    }

    g_assert (app->current_output != NULL);

    xrr_output_info_get_geometry (app->current_output, NULL, NULL, &output_width, &output_height);
    g_assert (output_width != 0 && output_height != 0);

    gtk_widget_set_sensitive (app->resolution_combo, TRUE);

    for (i = 0; modes[i] != NULL; ++i)
    {
        guint width, height;

        width = xrr_mode_get_width (modes[i]);
        height = xrr_mode_get_height (modes[i]);

        add_key (app->resolution_combo,
                 idle_free (make_resolution_string (width, height)),
                 width, height, 0, -1);
    }

    current = idle_free (make_resolution_string ((guint) output_width, (guint) output_height));

    if (!combo_select (app->resolution_combo, current))
    {
        guint best_w, best_h;

        find_best_mode (modes, &best_w, &best_h);
        combo_select (app->resolution_combo, idle_free (make_resolution_string (best_w, best_h)));
    }
}

static void
rebuild_gui (App *app)
{
    /* We would break spectacularly if we recursed, so
     * just assert if that happens
     */
    g_assert (app->ignore_gui_changes == FALSE);

    app->ignore_gui_changes = TRUE;

#if 0
    g_debug ("rebuild gui, is on: %d", xrr_output_info_is_active (app->current_output));
#endif

    rebuild_mirror_screens (app);
    rebuild_current_monitor_label (app);
    rebuild_on_off_radios (app);
    rebuild_resolution_combo (app);
    rebuild_rate_combo (app);
    rebuild_rotation_combo (app);

    gtk_widget_set_sensitive (app->primary_button, app->current_output && !xrr_output_info_get_primary(app->current_output));

    app->ignore_gui_changes = FALSE;
}

static gboolean
get_mode (GtkWidget *widget, int *width, int *height, int *freq, XrrRotation *rot)
{
    GtkTreeIter iter;
    GtkTreeModel *model;
    GtkComboBox *box = GTK_COMBO_BOX (widget);
    int dummy;

    if (!gtk_combo_box_get_active_iter (box, &iter))
	return FALSE;

    if (!width)
	width = &dummy;

    if (!height)
	height = &dummy;

    if (!freq)
	freq = &dummy;

    if (!rot)
	rot = (XrrRotation *)&dummy;

    model = gtk_combo_box_get_model (box);
    gtk_tree_model_get (model, &iter,
			1, width,
			2, height,
			3, freq,
			5, rot,
			-1);

    return TRUE;

}

static void
on_rotation_changed (GtkComboBox *box, gpointer data)
{
    App *app = data;
    XrrRotation rotation;

    if (!app->current_output)
	return;

    if (get_mode (app->rotation_combo, NULL, NULL, NULL, &rotation))
	xrr_output_info_set_rotation (app->current_output, rotation);

    foo_scroll_area_invalidate (FOO_SCROLL_AREA (app->area));
}

static void
on_rate_changed (GtkComboBox *box, gpointer data)
{
    App *app = data;
    int rate;

    if (!app->current_output)
	return;

    if (get_mode (app->refresh_combo, NULL, NULL, &rate, NULL))
	xrr_output_info_set_refresh_rate (app->current_output, rate);

    foo_scroll_area_invalidate (FOO_SCROLL_AREA (app->area));
}

static void
select_resolution_for_current_output (App *app)
{
    XrrMode **modes;
    int width, height;
    guint best_w, best_h;
    int x, y;

    xrr_output_info_get_geometry (app->current_output, &x, &y, NULL, NULL);

    width = xrr_output_info_get_preferred_width (app->current_output);
    height = xrr_output_info_get_preferred_height (app->current_output);

    if (width != 0 && height != 0)
    {
	xrr_output_info_set_geometry (app->current_output, x, y, width, height);
	return;
    }

    modes = get_current_modes (app);
    if (!modes)
	return;

    find_best_mode (modes, &best_w, &best_h);
    xrr_output_info_set_geometry (app->current_output, x, y, (int) best_w, (int) best_w);
}

static void
monitor_on_off_toggled_cb (GtkToggleButton *toggle, gpointer data)
{
    App *app = data;
    gboolean is_on;

    if (!app->current_output)
	return;

    if (!gtk_toggle_button_get_active (toggle))
	return;

    if (GTK_WIDGET (toggle) == app->monitor_on_radio)
	is_on = TRUE;
    else if (GTK_WIDGET (toggle) == app->monitor_off_radio)
	is_on = FALSE;
    else
    {
	g_assert_not_reached ();
	return;
    }

    xrr_output_info_set_active (app->current_output, is_on);

    if (is_on)
	select_resolution_for_current_output (app); /* The refresh rate will be picked in rebuild_rate_combo() */

    rebuild_gui (app);
    foo_scroll_area_invalidate (FOO_SCROLL_AREA (app->area));
}

static void
realign_outputs_after_resolution_change (App *app, XrrOutputInfo *output_that_changed, int old_width, int old_height)
{
    /* We find the outputs that were below or to the right of the output that
     * changed, and realign them; we also do that for outputs that shared the
     * right/bottom edges with the output that changed.  The outputs that are
     * above or to the left of that output don't need to change.
     */

    int i;
    int old_right_edge, old_bottom_edge;
    int dx, dy;
    int x, y, width, height;
    XrrOutputInfo **outputs;

    g_assert (app->current_configuration != NULL);

    xrr_output_info_get_geometry (output_that_changed, &x, &y, &width, &height);
    if (width == old_width && height == old_height)
	return;

    old_right_edge = x + old_width;
    old_bottom_edge = y + old_height;

    dx = width - old_width;
    dy = height - old_height;

    outputs = xrr_config_get_outputs (app->current_configuration);

    for (i = 0; outputs[i] != NULL; i++)
      {
        int output_x, output_y;
	int output_width, output_height;

	if (outputs[i] == output_that_changed || xrr_output_info_is_connected (outputs[i]))
	  continue;

	xrr_output_info_get_geometry (outputs[i], &output_x, &output_y, &output_width, &output_height);

	if (output_x >= old_right_edge)
	  output_x += dx;
	else if (output_x + output_width == old_right_edge)
	  output_x = x + width - output_width;

	if (output_y >= old_bottom_edge)
	    output_y += dy;
	else if (output_y + output_height == old_bottom_edge)
	    output_y = y + height - output_height;

	xrr_output_info_set_geometry (outputs[i], output_x, output_y, output_width, output_height);
    }
}

static void
on_resolution_changed (GtkComboBox *box, gpointer data)
{
    App *app = data;
    int old_width, old_height;
    int x, y;
    int width;
    int height;

    if (!app->current_output)
	return;

    xrr_output_info_get_geometry (app->current_output, &x, &y, &old_width, &old_height);

    if (get_mode (app->resolution_combo, &width, &height, NULL, NULL))
    {
	xrr_output_info_set_geometry (app->current_output, x, y, width, height);

	if (width == 0 || height == 0)
	    xrr_output_info_set_active (app->current_output, FALSE);
	else
	    xrr_output_info_set_active (app->current_output, TRUE);
    }

    realign_outputs_after_resolution_change (app, app->current_output, old_width, old_height);

    rebuild_rate_combo (app);
    rebuild_rotation_combo (app);

    foo_scroll_area_invalidate (FOO_SCROLL_AREA (app->area));
}

static void
lay_out_outputs_horizontally (App *app)
{
    int i;
    int x;
    XrrOutputInfo **outputs;

    /* Lay out all the monitors horizontally when "mirror screens" is turned
     * off, to avoid having all of them overlapped initially.  We put the
     * outputs turned off on the right-hand side.
     */

    x = 0;

    /* First pass, all "on" outputs */
    outputs = xrr_config_get_outputs (app->current_configuration);

    for (i = 0; outputs[i]; ++i)
    {
	int width, height;
	if (xrr_output_info_is_connected (outputs[i]) &&xrr_output_info_is_active (outputs[i]))
	{
	    xrr_output_info_get_geometry (outputs[i], NULL, NULL, &width, &height);
	    xrr_output_info_set_geometry (outputs[i], x, 0, width, height);
	    x += width;
	}
    }

    /* Second pass, all the black screens */

    for (i = 0; outputs[i]; ++i)
    {
	int width, height;
	if (!(xrr_output_info_is_connected (outputs[i]) && xrr_output_info_is_active (outputs[i])))
	  {
	    xrr_output_info_get_geometry (outputs[i], NULL, NULL, &width, &height);
	    xrr_output_info_set_geometry (outputs[i], x, 0, width, height);
	    x += width;
	}
    }

}

static void
on_clone_changed (GtkWidget *box, gpointer data)
{
    App *app = data;

    xrr_config_set_clone (app->current_configuration, gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (app->clone_checkbox)));

    if (xrr_config_get_clone (app->current_configuration)) {
        guint i;
        guint width;
        guint height;
        XrrOutputInfo **outputs = xrr_config_get_outputs (app->current_configuration);

        for (i = 0; outputs[i]; ++i) {
            if (xrr_output_info_is_connected(outputs[i])) {
                app->current_output = outputs[i];
                break;
            }
        }

        /* Turn on all the connected screens that support the best clone mode.
         * The user may hit "Mirror Screens", but he shouldn't have to turn on
         * all the required outputs as well.
         */

        get_clone_size (app->screen, &width, &height);

        for (i = 0; outputs[i]; i++) {
            int x, y;

            if (output_info_supports_mode (app, outputs[i], width, height)) {
                xrr_output_info_set_active (outputs[i], TRUE);
                xrr_output_info_get_geometry (outputs[i], &x, &y, NULL, NULL);
                xrr_output_info_set_geometry (outputs[i], x, y, (int) width, (int) height);
            }
	}
    } else {
	if (output_overlaps (app->current_output, app->current_configuration))
            lay_out_outputs_horizontally (app);
    }

    rebuild_gui (app);
}

#define SPACE 15
#define MARGIN  15

static void
get_geometry (XrrOutputInfo *output,
              int              *w,
              int              *h)
{
    XrrRotation rotation;

    if (xrr_output_info_is_active (output)) {
        xrr_output_info_get_geometry (output, NULL, NULL, w, h);
    } else {
        *h = xrr_output_info_get_preferred_height (output);
        *w = xrr_output_info_get_preferred_width (output);
    }
   rotation = xrr_output_info_get_rotation (output);
   if ((rotation & XRR_ROTATION_90) ||
       (rotation & XRR_ROTATION_270)) {
        int tmp;
        tmp = *h;
        *h = *w;
        *w = tmp;
   }
}

static GList *
list_connected_outputs (App   *app,
                        int   *total_w,
                        int   *total_h)
{
    guint i;
    int dummy;
    GList *result = NULL;
    XrrOutputInfo **outputs;

    if (!total_w)
        total_w = &dummy;
    if (!total_h)
        total_h = &dummy;

    *total_w = 0;
    *total_h = 0;

    outputs = xrr_config_get_outputs(app->current_configuration);
    for (i = 0; outputs[i] != NULL; ++i) {
        if (xrr_output_info_is_connected (outputs[i])) {
            int w, h;

            result = g_list_prepend (result, outputs[i]);

            get_geometry (outputs[i], &w, &h);

            *total_w += w;
            *total_h += h;
        }
    }

    return g_list_reverse (result);
}

static guint
get_n_connected (App *app)
{
    GList *connected_outputs = list_connected_outputs (app, NULL, NULL);
    guint n = g_list_length (connected_outputs);

    g_list_free (connected_outputs);

    return n;
}

static double
compute_scale (App *app)
{
    int available_w, available_h;
    int total_w, total_h;
    guint n_monitors;
    GdkRectangle viewport;
    GList *connected_outputs;

    foo_scroll_area_get_viewport (FOO_SCROLL_AREA (app->area), &viewport);

    connected_outputs = list_connected_outputs (app, &total_w, &total_h);

    n_monitors = g_list_length (connected_outputs);

    g_list_free (connected_outputs);

    available_w = viewport.width  - 2 * MARGIN - ((int) n_monitors - 1) * SPACE;
    available_h = viewport.height - 2 * MARGIN - ((int) n_monitors - 1) * SPACE;

    return MIN ((double)available_w / total_w, (double)available_h / total_h);
}

typedef struct Edge
{
    XrrOutputInfo *output;
    int x1, y1;
    int x2, y2;
} Edge;

typedef struct Snap
{
    Edge *snapper;		/* Edge that should be snapped */
    Edge *snappee;
    int dy, dx;
} Snap;

static void
add_edge (XrrOutputInfo *output, int x1, int y1, int x2, int y2, GArray *edges)
{
    Edge e;

    e.x1 = x1;
    e.x2 = x2;
    e.y1 = y1;
    e.y2 = y2;
    e.output = output;

    g_array_append_val (edges, e);
}

static void
list_edges_for_output (XrrOutputInfo *output, GArray *edges)
{
    int x, y, w, h;

    xrr_output_info_get_geometry (output, &x, &y, &w, &h);
    get_geometry (output, &w, &h); /* accounts for rotation */

    /* Top, Bottom, Left, Right */
    add_edge (output, x, y, x + w, y, edges);
    add_edge (output, x, y + h, x + w, y + h, edges);
    add_edge (output, x, y, x, y + h, edges);
    add_edge (output, x + w, y, x + w, y + h, edges);
}

static void
list_edges (XrrConfig *config, GArray *edges)
{
    int i;
    XrrOutputInfo **outputs = xrr_config_get_outputs (config);

    for (i = 0; outputs[i]; ++i)
    {
	if (xrr_output_info_is_connected (outputs[i]))
	    list_edges_for_output (outputs[i], edges);
    }
}

static gboolean
overlap (int s1, int e1, int s2, int e2)
{
    return (!(e1 < s2 || s1 >= e2));
}

static gboolean
horizontal_overlap (Edge *snapper, Edge *snappee)
{
    if (snapper->y1 != snapper->y2 || snappee->y1 != snappee->y2)
	return FALSE;

    return overlap (snapper->x1, snapper->x2, snappee->x1, snappee->x2);
}

static gboolean
vertical_overlap (Edge *snapper, Edge *snappee)
{
    if (snapper->x1 != snapper->x2 || snappee->x1 != snappee->x2)
	return FALSE;

    return overlap (snapper->y1, snapper->y2, snappee->y1, snappee->y2);
}

static void
add_snap (GArray *snaps, Snap snap)
{
    if (ABS (snap.dx) <= 200 || ABS (snap.dy) <= 200)
	g_array_append_val (snaps, snap);
}

static void
add_edge_snaps (Edge *snapper, Edge *snappee, GArray *snaps)
{
    Snap snap;

    snap.snapper = snapper;
    snap.snappee = snappee;

    if (horizontal_overlap (snapper, snappee))
    {
	snap.dx = 0;
	snap.dy = snappee->y1 - snapper->y1;

	add_snap (snaps, snap);
    }
    else if (vertical_overlap (snapper, snappee))
    {
	snap.dy = 0;
	snap.dx = snappee->x1 - snapper->x1;

	add_snap (snaps, snap);
    }

    /* Corner snaps */
    /* 1->1 */
    snap.dx = snappee->x1 - snapper->x1;
    snap.dy = snappee->y1 - snapper->y1;

    add_snap (snaps, snap);

    /* 1->2 */
    snap.dx = snappee->x2 - snapper->x1;
    snap.dy = snappee->y2 - snapper->y1;

    add_snap (snaps, snap);

    /* 2->2 */
    snap.dx = snappee->x2 - snapper->x2;
    snap.dy = snappee->y2 - snapper->y2;

    add_snap (snaps, snap);

    /* 2->1 */
    snap.dx = snappee->x1 - snapper->x2;
    snap.dy = snappee->y1 - snapper->y2;

    add_snap (snaps, snap);
}

static void
list_snaps (XrrOutputInfo *output, GArray *edges, GArray *snaps)
{
    guint i;

    for (i = 0; i < edges->len; ++i) {
        Edge *output_edge = &(g_array_index (edges, Edge, i));

        if (output_edge->output == output) {
            guint j;

            for (j = 0; j < edges->len; ++j) {
                Edge *edge = &(g_array_index (edges, Edge, j));

                if (edge->output != output)
		    add_edge_snaps (output_edge, edge, snaps);
            }
        }
    }
}

#if 0
static void
print_edge (Edge *edge)
{
    g_debug ("(%d %d %d %d)", edge->x1, edge->y1, edge->x2, edge->y2);
}
#endif

static gboolean
corner_on_edge (int x, int y, Edge *e)
{
    if (x == e->x1 && x == e->x2 && y >= e->y1 && y <= e->y2)
	return TRUE;

    if (y == e->y1 && y == e->y2 && x >= e->x1 && x <= e->x2)
	return TRUE;

    return FALSE;
}

static gboolean
edges_align (Edge *e1, Edge *e2)
{
    if (corner_on_edge (e1->x1, e1->y1, e2))
	return TRUE;

    if (corner_on_edge (e2->x1, e2->y1, e1))
	return TRUE;

    return FALSE;
}

static gboolean
output_is_aligned (XrrOutputInfo *output, GArray *edges)
{
    gboolean result = FALSE;
    guint i;

    for (i = 0; i < edges->len; ++i) {
        Edge *output_edge = &(g_array_index (edges, Edge, i));

        if (output_edge->output == output) {
            guint j;

	    for (j = 0; j < edges->len; ++j) {
                Edge *edge = &(g_array_index (edges, Edge, j));

                /* We are aligned if an output edge matches
                 * an edge of another output
                 */
                if ((edge->output != output_edge->output) &&
                    edges_align (output_edge, edge)) {
                    result = TRUE;
                    goto done;
                }
            }
        }
    }
done:

    return result;
}

static void
get_output_rect (XrrOutputInfo *output, GdkRectangle *rect)
{
    xrr_output_info_get_geometry (output, &rect->x, &rect->y, &rect->width, &rect->height);
    get_geometry (output, &rect->width, &rect->height); /* accounts for rotation */
}

static gboolean
output_overlaps (XrrOutputInfo *output, XrrConfig *config)
{
    int i;
    GdkRectangle output_rect;
    XrrOutputInfo **outputs;

    get_output_rect (output, &output_rect);

    outputs = xrr_config_get_outputs (config);
    for (i = 0; outputs[i]; ++i)
    {
	if (outputs[i] != output && xrr_output_info_is_connected (outputs[i]))
	{
	    GdkRectangle other_rect;

	    get_output_rect (outputs[i], &other_rect);
	    if (gdk_rectangle_intersect (&output_rect, &other_rect, NULL))
		return TRUE;
	}
    }

    return FALSE;
}

static gboolean
xrr_config_is_aligned (XrrConfig *config, GArray *edges)
{
    int i;
    gboolean result = TRUE;
    XrrOutputInfo **outputs;

    outputs = xrr_config_get_outputs(config);
    for (i = 0; outputs[i]; ++i)
    {
	if (xrr_output_info_is_connected (outputs[i]))
	{
	    if (!output_is_aligned (outputs[i], edges))
		return FALSE;

	    if (output_overlaps (outputs[i], config))
		return FALSE;
	}
    }

    return result;
}

struct GrabInfo
{
    int grab_x;
    int grab_y;
    int output_x;
    int output_y;
};

static gboolean
is_corner_snap (const Snap *s)
{
    return s->dx != 0 && s->dy != 0;
}

static int
compare_snaps (gconstpointer v1, gconstpointer v2)
{
    const Snap *s1 = v1;
    const Snap *s2 = v2;
    int sv1 = MAX (ABS (s1->dx), ABS (s1->dy));
    int sv2 = MAX (ABS (s2->dx), ABS (s2->dy));
    int d;

    d = sv1 - sv2;

    /* This snapping algorithm is good enough for rock'n'roll, but
     * this is probably a better:
     *
     *    First do a horizontal/vertical snap, then
     *    with the new coordinates from that snap,
     *    do a corner snap.
     *
     * Right now, it's confusing that corner snapping
     * depends on the distance in an axis that you can't actually see.
     *
     */
    if (d == 0)
    {
	if (is_corner_snap (s1) && !is_corner_snap (s2))
	    return -1;
	else if (is_corner_snap (s2) && !is_corner_snap (s1))
	    return 1;
	else
	    return 0;
    }
    else
    {
	return d;
    }
}

/* Sets a mouse cursor for a widget's window.  As a hack, you can pass
 * GDK_BLANK_CURSOR to mean "set the cursor to NULL" (i.e. reset the widget's
 * window's cursor to its default).
 */
static void
set_cursor (GtkWidget *widget, GdkCursorType type)
{
	GdkCursor *cursor;
	GdkWindow *window;

	if (type == GDK_BLANK_CURSOR)
	    cursor = NULL;
	else
	    cursor = gdk_cursor_new_for_display (gtk_widget_get_display (widget), type);

	window = gtk_widget_get_window (widget);

	if (window)
	    gdk_window_set_cursor (window, cursor);

	if (cursor)
	    g_object_unref (cursor);
}

static void
set_monitors_tooltip (App *app, gboolean is_dragging)
{
    const char *text;

    if (is_dragging)
	text = NULL;
    else
	text = _("Select a monitor to change its properties; drag it to rearrange its placement.");

    gtk_widget_set_tooltip_text (app->area, text);
}

static void
on_output_event (FooScrollArea      *area,
                 FooScrollAreaEvent *event,
                 gpointer            data)
{
    XrrOutputInfo *output = data;
    App *app = g_object_get_data (G_OBJECT (area), "app");

    /* If the mouse is inside the outputs, set the cursor to "you can move me".  See
     * on_canvas_event() for where we reset the cursor to the default if it
     * exits the outputs' area.
     */
    if (!xrr_config_get_clone (app->current_configuration) && get_n_connected (app) > 1)
	set_cursor (GTK_WIDGET (area), GDK_FLEUR);

    if (event->type == FOO_BUTTON_PRESS)
    {
	GrabInfo *info;

	app->current_output = output;

	rebuild_gui (app);
	set_monitors_tooltip (app, TRUE);

	if (!xrr_config_get_clone (app->current_configuration) && get_n_connected (app) > 1)
	{
	    int output_x, output_y;
	    xrr_output_info_get_geometry (output, &output_x, &output_y, NULL, NULL);

	    foo_scroll_area_begin_grab (area, on_output_event, data);

	    info = g_new0 (GrabInfo, 1);
	    info->grab_x = event->x;
	    info->grab_y = event->y;
	    info->output_x = output_x;
	    info->output_y = output_y;

	    xrr_output_info_set_grab_info (output, info);
	}

	foo_scroll_area_invalidate (area);
    }
    else
    {
	if (foo_scroll_area_is_grabbed (area))
	{
	    GrabInfo *info = xrr_output_info_get_grab_info (output);
	    double scale = compute_scale (app);
	    int old_x, old_y;
	    int width, height;
	    int new_x, new_y;
	    guint i;
	    GArray *edges, *snaps, *new_edges;

	    xrr_output_info_get_geometry (output, &old_x, &old_y, &width, &height);
	    new_x = info->output_x + (int) ((double)(event->x - info->grab_x) / scale);
	    new_y = info->output_y + (int) ((double)(event->y - info->grab_y) / scale);

	    xrr_output_info_set_geometry (output, new_x, new_y, width, height);

	    edges = g_array_new (TRUE, TRUE, sizeof (Edge));
	    snaps = g_array_new (TRUE, TRUE, sizeof (Snap));
	    new_edges = g_array_new (TRUE, TRUE, sizeof (Edge));

	    list_edges (app->current_configuration, edges);
	    list_snaps (output, edges, snaps);

	    g_array_sort (snaps, compare_snaps);

	    xrr_output_info_set_geometry (output, new_x, new_y, width, height);

	    for (i = 0; i < snaps->len; ++i)
	    {
		Snap *snap = &(g_array_index (snaps, Snap, i));
		GArray *new_edges = g_array_new (TRUE, TRUE, sizeof (Edge));

		xrr_output_info_set_geometry (output, new_x + snap->dx, new_y + snap->dy, width, height);

		g_array_set_size (new_edges, 0);
		list_edges (app->current_configuration, new_edges);

		if (xrr_config_is_aligned (app->current_configuration, new_edges))
		{
		    g_array_free (new_edges, TRUE);
		    break;
		}
		else
		{
		    xrr_output_info_set_geometry (output, info->output_x, info->output_y, width, height);
		}
	    }

	    g_array_free (new_edges, TRUE);
	    g_array_free (snaps, TRUE);
	    g_array_free (edges, TRUE);

	    if (event->type == FOO_BUTTON_RELEASE)
	    {
		foo_scroll_area_end_grab (area);
		set_monitors_tooltip (app, FALSE);

		g_free (xrr_output_info_get_grab_info (output));
		xrr_output_info_set_grab_info (output, NULL);

#if 0
		g_debug ("new position: %d %d %d %d", output->x, output->y, output->width, output->height);
#endif
	    }

	    foo_scroll_area_invalidate (area);
	}
    }
}

static void
on_canvas_event (FooScrollArea *area,
		 FooScrollAreaEvent *event,
		 gpointer data)
{
    /* If the mouse exits the outputs, reset the cursor to the default.  See
     * on_output_event() for where we set the cursor to the movement cursor if
     * it is over one of the outputs.
     */
    set_cursor (GTK_WIDGET (area), GDK_BLANK_CURSOR);
}

static PangoLayout *
get_display_name (App *app,
		  XrrOutputInfo *output)
{
    char *text;
    PangoLayout * layout;

    if (xrr_config_get_clone (app->current_configuration)) {
    /* Translators:  this is the feature where what you see on your laptop's
     * screen is the same as your external monitor.  Here, "Mirror" is being
     * used as an adjective, not as a verb.  For example, the Spanish
     * translation could be "Pantallas en Espejo", *not* "Espejar Pantallas".
     */
        text = g_strdup_printf (_("Mirror Screens"));
    }
    else {
        text = g_strdup_printf ("<b>%s</b>\n<small>%s</small>", xrr_output_info_get_display_name (output), xrr_output_info_get_name (output));
    }
    layout = gtk_widget_create_pango_layout (GTK_WIDGET (app->area), text);
    pango_layout_set_markup (layout, text, -1);
    g_free (text);
    pango_layout_set_alignment (layout, PANGO_ALIGN_CENTER);
    return layout;
}

static void
paint_background (FooScrollArea *area,
		  cairo_t       *cr)
{
    GdkRectangle viewport;
    GtkWidget *widget;
    GtkStyleContext *widget_style;
    GdkRGBA *base_color = NULL;
    GdkRGBA dark_color;

    widget = GTK_WIDGET (area);

    foo_scroll_area_get_viewport (area, &viewport);

    widget_style = gtk_widget_get_style_context (widget);

    gtk_style_context_save (widget_style);
    gtk_style_context_set_state (widget_style, GTK_STATE_FLAG_SELECTED);
    gtk_style_context_get (widget_style,
                           gtk_style_context_get_state (widget_style),
                           GTK_STYLE_PROPERTY_BACKGROUND_COLOR, &base_color,
                           NULL);
    gtk_style_context_restore (widget_style);
    gdk_cairo_set_source_rgba(cr, base_color);

    dark_color = *base_color;
    dark_color.red *= 0.7;
    dark_color.green *= 0.7;
    dark_color.blue *= 0.7;
    gdk_rgba_free (base_color);

    cairo_rectangle (cr,
		     viewport.x, viewport.y,
		     viewport.width, viewport.height);

    cairo_fill_preserve (cr);

    foo_scroll_area_add_input_from_fill (area, cr, on_canvas_event, NULL);

    gdk_cairo_set_source_rgba (cr, &dark_color);

    cairo_stroke (cr);
}

static void
paint_output (App     *app,
              cairo_t *cr,
              guint    i)
{
    int w, h;
    double scale = compute_scale (app);
    double x, y;
    int output_x, output_y;
    XrrRotation rotation;
    int total_w, total_h;
    GList *connected_outputs = list_connected_outputs (app, &total_w, &total_h);
    XrrOutputInfo *output = g_list_nth_data (connected_outputs, i);
    PangoLayout *layout = get_display_name (app, output);
    PangoRectangle ink_extent, log_extent;
    GdkRectangle viewport;
    GdkRGBA output_color;
    double r, g, b;
    double available_w;
    double factor;

    cairo_save (cr);

    foo_scroll_area_get_viewport (FOO_SCROLL_AREA (app->area), &viewport);

    get_geometry (output, &w, &h);

#if 0
    g_debug ("%s (%p) geometry %d %d %d", output->name, output,
	     w, h, output->rate);
#endif

    viewport.height -= 2 * MARGIN;
    viewport.width -= 2 * MARGIN;

    xrr_output_info_get_geometry (output, &output_x, &output_y, NULL, NULL);
    x = output_x * scale + MARGIN + (viewport.width - total_w * scale) / 2.0;
    y = output_y * scale + MARGIN + (viewport.height - total_h * scale) / 2.0;

#if 0
    g_debug ("scaled: %f %f", x, y);

    g_debug ("scale: %f", scale);

    g_debug ("%f %f %f %f", x, y, w * scale + 0.5, h * scale + 0.5);
#endif

    cairo_translate (cr,
		     x + (w * scale + 0.5) / 2,
		     y + (h * scale + 0.5) / 2);

    /* rotation is already applied in get_geometry */

    rotation = xrr_output_info_get_rotation (output);
    if (rotation & XRR_REFLECT_X)
	cairo_scale (cr, -1, 1);

    if (rotation & XRR_REFLECT_Y)
	cairo_scale (cr, 1, -1);

    cairo_translate (cr,
		     - x - (w * scale + 0.5) / 2,
		     - y - (h * scale + 0.5) / 2);

    cairo_rectangle (cr, x, y, w * scale + 0.5, h * scale + 0.5);
    cairo_clip_preserve (cr);

    xrr_labeler_get_rgba_for_output (app->labeler, output, &output_color);
    r = output_color.red;
    g = output_color.green;
    b = output_color.blue;

    if (!xrr_output_info_is_active (output))
    {
	/* If the output is turned off, just darken the selected color */
	r *= 0.2;
	g *= 0.2;
	b *= 0.2;
    }

    cairo_set_source_rgba (cr, r, g, b, 1.0);

    foo_scroll_area_add_input_from_fill (FOO_SCROLL_AREA (app->area),
					 cr, on_output_event, output);
    cairo_fill (cr);

    if (output == app->current_output)
    {
	cairo_rectangle (cr, x + 2, y + 2, w * scale + 0.5 - 4, h * scale + 0.5 - 4);

	cairo_set_line_width (cr, 4);
	cairo_set_source_rgba (cr, 0.33, 0.43, 0.57, 1.0);
	cairo_stroke (cr);
    }

    cairo_rectangle (cr, x + 0.5, y + 0.5, w * scale + 0.5 - 1, h * scale + 0.5 - 1);

    cairo_set_line_width (cr, 1);
    cairo_set_source_rgba (cr, 0.0, 0.0, 0.0, 1.0);

    cairo_stroke (cr);
    cairo_set_line_width (cr, 2);

    layout_set_font (layout, "Sans 12");
    pango_layout_get_pixel_extents (layout, &ink_extent, &log_extent);

    available_w = w * scale + 0.5 - 6; /* Same as the inner rectangle's width, minus 1 pixel of padding on each side */
    if (available_w < ink_extent.width)
	factor = available_w / ink_extent.width;
    else
	factor = 1.0;

    cairo_move_to (cr,
		   x + ((w * scale + 0.5) - factor * log_extent.width) / 2,
		   y + ((h * scale + 0.5) - factor * log_extent.height) / 2);

    cairo_scale (cr, factor, factor);

    if (xrr_output_info_is_active (output))
	cairo_set_source_rgb (cr, 0.0, 0.0, 0.0);
    else
	cairo_set_source_rgb (cr, 1.0, 1.0, 1.0);

    pango_cairo_show_layout (cr, layout);

    cairo_restore (cr);

    g_object_unref (layout);
    g_list_free (connected_outputs);
}

static void
on_area_paint (FooScrollArea *area,
	       cairo_t	     *cr,
	       gpointer	      data)
{
    App *app = data;
    GList *connected_outputs = NULL;
    GList *list;

    paint_background (area, cr);

    if (!app->current_configuration)
	return;

    connected_outputs = list_connected_outputs (app, NULL, NULL);

#if 0
    double scale;
    scale = compute_scale (app);
    g_debug ("scale: %f", scale);
#endif

    for (list = connected_outputs; list != NULL; list = list->next)
    {
        int pos;

        if ((pos = g_list_position (connected_outputs, list)) != -1)
            paint_output (app, cr, (guint) pos);

        if (xrr_config_get_clone (app->current_configuration))
            break;
    }

    g_list_free (connected_outputs);
}

static void
make_text_combo (GtkWidget *widget, int sort_column)
{
    GtkComboBox *box = GTK_COMBO_BOX (widget);
    GtkListStore *store = gtk_list_store_new (
	6,
	G_TYPE_STRING,		/* Text */
	G_TYPE_INT,		/* Width */
	G_TYPE_INT,		/* Height */
	G_TYPE_INT,		/* Frequency */
	G_TYPE_INT,		/* Width * Height */
	G_TYPE_INT);		/* Rotation */

    GtkCellRenderer *cell;

    gtk_cell_layout_clear (GTK_CELL_LAYOUT (widget));

    gtk_combo_box_set_model (box, GTK_TREE_MODEL (store));

    cell = gtk_cell_renderer_text_new ();
    gtk_cell_layout_pack_start (GTK_CELL_LAYOUT (box), cell, TRUE);
    gtk_cell_layout_set_attributes (GTK_CELL_LAYOUT (box), cell,
				    "text", 0,
				    NULL);

    if (sort_column != -1)
    {
	gtk_tree_sortable_set_sort_column_id (GTK_TREE_SORTABLE (store),
					      sort_column,
					      GTK_SORT_DESCENDING);
    }
}

static void
compute_virtual_size_for_configuration (XrrConfig *config, int *ret_width, int *ret_height)
{
    int i;
    int width, height;
    int output_x, output_y, output_width, output_height;
    XrrOutputInfo **outputs;

    width = height = 0;

    outputs = xrr_config_get_outputs (config);
    for (i = 0; outputs[i] != NULL; i++)
    {
	if (xrr_output_info_is_active (outputs[i]))
	{
	    XrrRotation rotation;

	    xrr_output_info_get_geometry (outputs[i], &output_x, &output_y, &output_width, &output_height);

	    rotation = xrr_output_info_get_rotation (outputs[i]);
	    if (rotation & (XRR_ROTATION_90 | XRR_ROTATION_270))
	    {
		int tmp = output_width;
		output_width = output_height;
		output_height = tmp;
	    }

	    width = MAX (width, output_x + output_width);
	    height = MAX (height, output_y + output_height);
	}
    }

    *ret_width = width;
    *ret_height = height;
}

static gboolean
check_required_virtual_size (App *app)
{
    int req_width, req_height;
    int min_width, max_width;
    int min_height, max_height;

    compute_virtual_size_for_configuration (app->current_configuration, &req_width, &req_height);

    xrr_screen_get_ranges (app->screen, &min_width, &max_width, &min_height, &max_height);

#if 0
    g_debug ("X Server supports:");
    g_debug ("min_width = %d, max_width = %d", min_width, max_width);
    g_debug ("min_height = %d, max_height = %d", min_height, max_height);

    g_debug ("Requesting size of %dx%d", req_width, req_height);
#endif

    if (!(min_width <= req_width && req_width <= max_width
	  && min_height <= req_height && req_height <= max_height))
    {
        char *primary = g_strdup_printf (_("Virtual screen size too large"));
        char *secondary = g_strdup_printf (_("The requested screen size (%dx%d) exceeds the X server's maximum (%dx%d).\n"
                                             "Some configurations may not work correctly."),
                                           req_width, req_height, max_width, max_height);
        error_message (app, primary, secondary);
        g_free (primary);
        g_free (secondary);

        return FALSE;
    }

    return TRUE;
}

static gboolean
sanitize_configuration (App *app)
{
    xrr_config_sanitize (app->current_configuration);

    if (!check_required_virtual_size (app))
        return FALSE;

    foo_scroll_area_invalidate (FOO_SCROLL_AREA (app->area));

    return TRUE;
}

static void
apply (App *app)
{
    GError *error = NULL;

    if (!sanitize_configuration (app))
	return;

    /* Apply the configuration directly to the X server */
    if (!xrr_config_apply_with_time (app->current_configuration,
                                         app->screen,
                                         app->apply_button_clicked_timestamp,
                                         &error))
    {
        error_message (app, _("Could not apply the monitor configuration"), error->message);
        g_error_free (error);
        return;
    }

    save_configuration (app);
}

static void
on_detect_displays (GtkWidget *widget, gpointer data)
{
    App *app = data;
    GError *error;

    error = NULL;
    if (!xrr_screen_refresh (app->screen, &error)) {
	if (error) {
	    error_message (app, _("Could not detect displays"), error->message);
	    g_error_free (error);
	}
	return;
    }

    on_screen_changed (app->screen, app);
}

static void
set_primary (GtkWidget *widget, gpointer data)
{
    App *app = data;
    int i;
    XrrOutputInfo **outputs;

    if (!app->current_output)
        return;

    outputs = xrr_config_get_outputs (app->current_configuration);
    for (i=0; outputs[i]!=NULL; i++) {
        xrr_output_info_set_primary (outputs[i], outputs[i] == app->current_output);
    }

    gtk_widget_set_sensitive (app->primary_button, !xrr_output_info_get_primary(app->current_output));
}

static XrrOutputInfo *
get_nearest_output (XrrConfig *configuration, int x, int y)
{
    int i;
    int nearest_index;
    int nearest_dist;
    XrrOutputInfo **outputs;

    nearest_index = -1;
    nearest_dist = G_MAXINT;

    outputs = xrr_config_get_outputs (configuration);
    for (i = 0; outputs[i] != NULL; i++)
    {
	int dist_x, dist_y;
	int output_x, output_y, output_width, output_height;

	if (!(xrr_output_info_is_connected(outputs[i]) && xrr_output_info_is_active (outputs[i])))
	    continue;

	xrr_output_info_get_geometry (outputs[i], &output_x, &output_y, &output_width, &output_height);
	if (x < output_x)
	    dist_x = output_x - x;
	else if (x >= output_x + output_width)
	    dist_x = x - (output_x + output_width) + 1;
	else
	    dist_x = 0;

	if (y < output_y)
	    dist_y = output_y - y;
	else if (y >= output_y + output_height)
	    dist_y = y - (output_y + output_height) + 1;
	else
	    dist_y = 0;

	if (MIN (dist_x, dist_y) < nearest_dist)
	{
	    nearest_dist = MIN (dist_x, dist_y);
	    nearest_index = i;
	}
    }

    if (nearest_index != -1)
	return outputs[nearest_index];
    else
	return NULL;

}

/* Gets the output that contains the largest intersection with the window.
 * Logic stolen from gdk_screen_get_monitor_at_window().
 */
static XrrOutputInfo *
get_output_for_window (XrrConfig *configuration, GdkWindow *window)
{
    GdkRectangle win_rect;
    int i;
    int largest_area;
    int largest_index;
    XrrOutputInfo **outputs;

    gdk_window_get_geometry (window, &win_rect.x, &win_rect.y, &win_rect.width, &win_rect.height);
    gdk_window_get_origin (window, &win_rect.x, &win_rect.y);

    largest_area = 0;
    largest_index = -1;

    outputs = xrr_config_get_outputs (configuration);
    for (i = 0; outputs[i] != NULL; i++)
    {
	GdkRectangle output_rect, intersection;

	xrr_output_info_get_geometry (outputs[i], &output_rect.x, &output_rect.y, &output_rect.width, &output_rect.height);

	if (xrr_output_info_is_connected (outputs[i]) && gdk_rectangle_intersect (&win_rect, &output_rect, &intersection))
	{
	    int area;

	    area = intersection.width * intersection.height;
	    if (area > largest_area)
	    {
		largest_area = area;
		largest_index = i;
	    }
	}
    }

    if (largest_index != -1)
	return outputs[largest_index];
    else
	return get_nearest_output (configuration,
				   win_rect.x + win_rect.width / 2,
				   win_rect.y + win_rect.height / 2);
}

/* We select the current output, i.e. select the one being edited, based on
 * which output is showing the configuration dialog.
 */
static void
select_current_output_from_dialog_position (App *app)
{
    if (gtk_widget_get_realized (app->dialog))
	app->current_output = get_output_for_window (app->current_configuration, gtk_widget_get_window (app->dialog));
    else
	app->current_output = NULL;

    rebuild_gui (app);
}

/* This is a GtkWidget::map-event handler.  We wait for the display-properties
 * dialog to be mapped, and then we select the output which corresponds to the
 * monitor on which the dialog is being shown.
 */
static gboolean
dialog_map_event_cb (GtkWidget *widget, GdkEventAny *event, gpointer data)
{
    App *app = data;

    select_current_output_from_dialog_position (app);
    return FALSE;
}

static void
apply_button_clicked_cb (GtkButton *button, gpointer data)
{
    App *app = data;

    /* We simply store the timestamp at which the Apply button was clicked.
     * We'll just wait for the dialog to return from gtk_dialog_run(), and
     * *then* use the timestamp when applying the RANDR configuration.
     */

    app->apply_button_clicked_timestamp = gtk_get_current_event_time ();
}

static GtkWidget*
_gtk_builder_get_widget (GtkBuilder *builder, const gchar *name)
{
    return GTK_WIDGET (gtk_builder_get_object (builder, name));
}

static void
run_application (App *app)
{
    GtkBuilder *builder;
    GtkWidget *align;
    GError *error = NULL;

    builder = gtk_builder_new_from_resource ("/org/x11/display/display-capplet.ui");

    app->gdk_screen = gdk_screen_get_default ();
    app->screen = xrr_screen_new (app->gdk_screen, &error);
    if (!app->screen)
    {
	error_message (NULL, _("Could not get screen information"),
		       error ? error->message : _("Unknown error"));
	if (error)
	    g_error_free (error);
	g_object_unref (builder);
	return;
    }

    app->monitors_changed_id = g_signal_connect (app->gdk_screen, "monitors-changed",
						  G_CALLBACK (on_monitors_changed), app);

    app->dialog = _gtk_builder_get_widget (builder, "dialog");
    gtk_window_set_application (GTK_WINDOW (app->dialog), app->application);
    g_signal_connect_after (app->dialog, "map-event",
			    G_CALLBACK (dialog_map_event_cb), app);

    /* Ensure the App structure is freed when the dialog is destroyed */
    g_signal_connect (app->dialog, "destroy", G_CALLBACK (on_dialog_destroy), app);

    gtk_window_set_default_icon_name ("preferences-desktop-display");
    gtk_window_set_icon_name (GTK_WINDOW (app->dialog),
			      "preferences-desktop-display");

    app->current_monitor_event_box = _gtk_builder_get_widget (builder,
    						   "current_monitor_event_box");
    app->current_monitor_label = _gtk_builder_get_widget (builder,
    						       "current_monitor_label");

    app->monitor_on_radio = _gtk_builder_get_widget (builder,
    						     "monitor_on_radio");
    app->monitor_off_radio = _gtk_builder_get_widget (builder,
    						      "monitor_off_radio");
    g_signal_connect (app->monitor_on_radio, "toggled",
		      G_CALLBACK (monitor_on_off_toggled_cb), app);
    g_signal_connect (app->monitor_off_radio, "toggled",
		      G_CALLBACK (monitor_on_off_toggled_cb), app);

    app->resolution_combo = _gtk_builder_get_widget (builder,
    						     "resolution_combo");
    g_signal_connect (app->resolution_combo, "changed",
		      G_CALLBACK (on_resolution_changed), app);

    app->refresh_combo = _gtk_builder_get_widget (builder, "refresh_combo");
    g_signal_connect (app->refresh_combo, "changed",
		      G_CALLBACK (on_rate_changed), app);

    app->rotation_combo = _gtk_builder_get_widget (builder, "rotation_combo");
    g_signal_connect (app->rotation_combo, "changed",
		      G_CALLBACK (on_rotation_changed), app);

    app->clone_checkbox = _gtk_builder_get_widget (builder, "clone_checkbox");
    g_signal_connect (app->clone_checkbox, "toggled",
		      G_CALLBACK (on_clone_changed), app);

    g_signal_connect (_gtk_builder_get_widget (builder, "detect_displays_button"),
		      "clicked", G_CALLBACK (on_detect_displays), app);

    app->primary_button = _gtk_builder_get_widget (builder, "primary_button");

    g_signal_connect (app->primary_button, "clicked", G_CALLBACK (set_primary), app);

    make_text_combo (app->resolution_combo, 4);
    make_text_combo (app->refresh_combo, 3);
    make_text_combo (app->rotation_combo, -1);

    /* Scroll Area */
    app->area = (GtkWidget *)foo_scroll_area_new ();

    g_object_set_data (G_OBJECT (app->area), "app", app);

    set_monitors_tooltip (app, FALSE);

    /* FIXME: this should be computed dynamically */
    foo_scroll_area_set_min_size (FOO_SCROLL_AREA (app->area), -1, 200);
    gtk_widget_show (app->area);
    g_signal_connect (app->area, "paint",
		      G_CALLBACK (on_area_paint), app);
    g_signal_connect (app->area, "viewport_changed",
		      G_CALLBACK (on_viewport_changed), app);

    align = _gtk_builder_get_widget (builder, "align");

    gtk_container_add (GTK_CONTAINER (align), app->area);

    app->apply_button = _gtk_builder_get_widget (builder, "apply_button");
    g_signal_connect (app->apply_button, "clicked",
		      G_CALLBACK (apply_button_clicked_cb), app);

    on_screen_changed (app->screen, app);

    g_object_unref (builder);

restart:
    switch (gtk_dialog_run (GTK_DIALOG (app->dialog)))
    {
    default:
	/* Fall Through */
    case GTK_RESPONSE_DELETE_EVENT:
    case GTK_RESPONSE_CLOSE:
#if 0
	g_debug ("Close");
#endif
	break;

    case GTK_RESPONSE_HELP:
        gtk_show_uri_on_window (GTK_WINDOW (app->dialog),
                                "help:x11-display-properties",
                                gtk_get_current_event_time (),
                                &error);
        if (error)
        {
            error_message (app, _("Could not open help content"), error->message);
            g_error_free (error);
        }
	goto restart;
	break;

    case GTK_RESPONSE_APPLY:
	apply (app);
	goto restart;
	break;
    }

    gtk_widget_destroy (app->dialog);
}

static void
app_activate (GtkApplication *gtk_app, gpointer user_data)
{
    App *app;

    /* Check if we already have a running instance */
    app = g_object_get_data (G_OBJECT (gtk_app), "app");
    if (app && app->dialog) {
        gtk_window_present (GTK_WINDOW (app->dialog));
        return;
    }

    /* Create new instance */
    app = g_new0 (App, 1);
    app->application = gtk_app;
    /* Store it on the application */
    g_object_set_data (G_OBJECT (gtk_app), "app", app);
    run_application (app);
}


int
main (int argc, char **argv)
{
    GtkApplication *gtk_app;
    int status;

#ifdef ENABLE_NLS
    bindtextdomain (GETTEXT_PACKAGE, LOCALEDIR);
    bind_textdomain_codeset (GETTEXT_PACKAGE, "UTF-8");
    textdomain (GETTEXT_PACKAGE);
#endif /* ENABLE_NLS */

    gtk_app = gtk_application_new ("org.x11.display-properties",
                                   G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect (gtk_app, "activate", G_CALLBACK (app_activate), NULL);
    status = g_application_run (G_APPLICATION (gtk_app), argc, argv);
    g_object_unref (gtk_app);

    return status;
}
