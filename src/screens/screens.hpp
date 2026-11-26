#pragma once

#include <gtk-2.0/gtk/gtk.h>

namespace ui {

GtkWidget *build_main_screen();
GtkWidget *build_led_screen();
GtkWidget *build_viewer_screen();

void led_screen_set_target(int device, const char *label);

void viewer_set_target(const char *path);

} // namespace ui
