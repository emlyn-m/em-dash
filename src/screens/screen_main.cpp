#include "cairo.h"
#include "config.hpp"
#include "gdk/gdk.h"
#include "glib.h"
#include "gtk/gtk.h"
#include "log.hpp"
#include "net/alerts.hpp"
#include "net/backlight.hpp"
#include "net/calendar.hpp"
#include "net/findmy.hpp"
#include "net/shell.hpp"
#include "net/telem.hpp"
#include "pango/pango-font.h"
#include "screens/screens.hpp"

#include "net/weather.hpp"
#include "screens/nav.hpp"
#include "theme.hpp"
#include "widgets/clock.hpp"
#include "widgets/common.hpp"
#include "widgets/slider.hpp"
#include "widgets/widgets.hpp"

namespace ui {

namespace {

void put(GtkWidget *fixed, GtkWidget *child, int x, int y) {
  gtk_fixed_put(GTK_FIXED(fixed), child, x, y);
}

struct LedButton {
  int device;
  const char *label;
};
gboolean open_led(GtkWidget *, GdkEventButton *, gpointer d) {
  auto *b = static_cast<LedButton *>(d);
  led_screen_set_target(b->device, b->label);
  navigate(SCREEN_LED);
  return TRUE;
}

gboolean draw_backdrop(GtkWidget *w, GdkEventExpose *, gpointer) {
  cairo_t *cr = gdk_cairo_create(w->window);
  paint_dots(cr, w->allocation.width, w->allocation.height);

  set_rgb(cr, BLACK);
  cairo_rectangle(cr, 30, 259, 1380, 10);
  cairo_fill(cr);

  clock_paint(cr);

  cairo_destroy(cr);
  return TRUE;
}

GtkWidget *make_backdrop() {
  GtkWidget *a = gtk_drawing_area_new();
  gtk_widget_set_size_request(a, SCREEN_W, SCREEN_H);
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_backdrop), nullptr);
  return a;
}

gboolean draw_findmy(GtkWidget *w, GdkEventExpose *, gpointer) {
  FindMy_State fm = findmy_state();

  cairo_t *cr = detail::begin_paint(w);
  const int W = w->allocation.width, H = w->allocation.height;

  if (fm.initialized == FINDMY_INITIALIZING || fm.loading) {
    paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);
    draw_text(cr, 12, 12, W - 24, H - 24, BLACK,
              fm.initialized == FINDMY_INITIALIZING ? "initializing findmy..."
              : fm.playing                          ? "stopping..."
                                                    : "starting...",
              12, PANGO_WEIGHT_BOLD, 0, 0.5);
  } else {
    set_rgb(cr, BLACK);
    cairo_paint(cr);
    draw_text(cr, 12, 12, W - 24, H - 24, WHITE,
              fm.initialized == FINDMY_INIT_FAILED ? " findmy init failed!"
              : fm.playing                         ? " pixel playing!"
                                                   : " ping pixel",
              14, PANGO_WEIGHT_BOLD, 0, 0.5);
  }

  cairo_destroy(cr);
  return TRUE;
}

struct BrightnessInfo {
  cairo_surface_t *icon;
  float *level; // [0,1]
};

gboolean draw_brightness_info(GtkWidget *w, GdkEventExpose *, gpointer d) {
  auto *info = static_cast<BrightnessInfo *>(d);
  char level_buf[16] = {0};
  snprintf(level_buf, 16, "%.1f%%", 100 * *info->level);

  cairo_t *cr = detail::begin_paint(w);
  const int W = w->allocation.width, H = w->allocation.height;

  paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);
  if (cairo_surface_status(info->icon) == CAIRO_STATUS_SUCCESS) {
    cairo_save(cr);
    cairo_scale(cr, (double)W / cairo_image_surface_get_width(info->icon),
                (double)H / cairo_image_surface_get_height(info->icon));
    cairo_set_source_surface(cr, info->icon, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
  }

  cairo_set_operator(cr, CAIRO_OPERATOR_DIFFERENCE);
  draw_text(cr, 0, H - 20, W, 20, WHITE, level_buf, 12, PANGO_WEIGHT_BOLD, 1.0,
            0.5);

  cairo_destroy(cr);
  return TRUE;
}

GtkWidget *make_brightness_info(float *level) {
  char path[128] = {0};
  snprintf(path, 128, "%s/designs/priv-brightness.png",
           get_attr_str("ASSET_PATH"));
  GtkWidget *a = detail::new_area(75, 75);
  auto *info = detail::attach(
      a, BrightnessInfo{cairo_image_surface_create_from_png(path), level});
  if (cairo_surface_status(info->icon))
    LOG(PRI_ERR, "brightness icon failed to load: %s\n",
        cairo_status_to_string(cairo_surface_status(info->icon)));
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_brightness_info), info);
  return a;
}

int findmy_cb(GtkWidget *, GdkEventButton *, gpointer) {
  const FindMy_State fm = findmy_state();
  if (fm.initialized == FINDMY_INIT_SUCCESS && !fm.loading) {
    findmy_ping();
  }
  return TRUE;
}

GtkWidget *make_findmy() {
  GtkWidget *a = detail::new_area(245, 50);
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_findmy), NULL);
  detail::make_clickable(a, findmy_cb, NULL);
  return a;
}

gboolean draw_shell(GtkWidget *w, GdkEventExpose *, gpointer) {
  const Shell_State shell = shell_state();
  cairo_t *cr = detail::begin_paint(w);
  const int W = w->allocation.width, H = w->allocation.height;

  char rs_title_buf[32] = {0};

  if (shell.sh_active) {
    paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);
    snprintf(rs_title_buf, 32, "%s:%d", shell.ip.c_str(), shell.port);
    draw_text(cr, 12, 12, W - 24, H - 24, BLACK, rs_title_buf, 12,
              PANGO_WEIGHT_BOLD, 0, 0.5);
  } else {
    set_rgb(cr, BLACK);
    cairo_paint(cr);
    draw_text(cr, 12, 12, W - 24, H - 24, WHITE, "shell", 12, PANGO_WEIGHT_BOLD,
              0, 0.5);

    if (shell.sh_ecode) {
      draw_text(cr, 12, 12, W - 24, H - 24, WHITE, ":(", 12, PANGO_WEIGHT_BOLD,
                1, 0.5);
    }
  }

  cairo_destroy(cr);
  return TRUE;
}

int shell_cb(GtkWidget *w, GdkEventButton *, gpointer) {
  shell_tryconn();
  return TRUE;
}

GtkWidget *make_shell() {
  GtkWidget *sh = detail::new_area(236, 50);
  g_signal_connect(sh, "expose-event", G_CALLBACK(draw_shell), NULL);
  detail::make_clickable(sh, shell_cb, NULL);
  return sh;
}

gboolean draw_logs(GtkWidget *w, GdkEventExpose *, gpointer) {
  const Shell_State shell = shell_state();
  cairo_t *cr = detail::begin_paint(w);
  const int W = w->allocation.width, H = w->allocation.height;

  char rs_title_buf[32] = {0};

  if (shell.lg_active) {
    paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);
    snprintf(rs_title_buf, 32, "%s:%d", shell.ip.c_str(), shell.port);
    draw_text(cr, 12, 12, W - 24, H - 24, BLACK, rs_title_buf, 12,
              PANGO_WEIGHT_BOLD, 0, 0.5);
  } else {
    set_rgb(cr, BLACK);
    cairo_paint(cr);
    draw_text(cr, 12, 12, W - 24, H - 24, WHITE, "logs", 14, PANGO_WEIGHT_BOLD,
              0, 0.5);

    if (shell.lg_ecode) {
      draw_text(cr, 12, 12, W - 24, H - 24, WHITE, ":(", 14, PANGO_WEIGHT_BOLD,
                1, 0.5);
    }
  }

  cairo_destroy(cr);
  return TRUE;
}

int logs_cb(GtkWidget *w, GdkEventButton *, gpointer) {
  shell_dumplogs();
  return TRUE;
}

GtkWidget *make_logs() {
  GtkWidget *lg = detail::new_area(236, 50);
  g_signal_connect(lg, "expose-event", G_CALLBACK(draw_logs), NULL);
  detail::make_clickable(lg, logs_cb, NULL);
  return lg;
}

} // namespace

GtkWidget *build_main_screen() {
  GtkWidget *fixed = gtk_fixed_new();

  GtkWidget *backdrop = make_backdrop();
  put(fixed, backdrop, 0, 0);
  clock_start(backdrop);

  // Weather
  GtkWidget *weather_summary = make_weather_summary_surface(221, 145);
  GtkWidget *weather = make_weather_surface(276, 443);
  put(fixed, weather_summary, 55, 312);
  put(fixed, weather, 30, 457);
  weather_start([weather, weather_summary] {
    gtk_widget_queue_draw(weather);
    gtk_widget_queue_draw(weather_summary);
  });

  // Telemetry
  GtkWidget *telem = make_telem_surface(324, 737);
  put(fixed, telem, 1065, 293);
  telem_start([telem] { gtk_widget_queue_draw(telem); });

  // Calendar
  GtkWidget *todo = make_todo_surface(345, 354);
  put(fixed, todo, 336, 293);
  GtkWidget *calendar = make_calendar_surface(345, 353);
  put(fixed, calendar, 690, 294);

  calendar_start([calendar] { gtk_widget_queue_draw(calendar); },
                 [todo] { gtk_widget_queue_draw(todo); });

  // Alerts
  GtkWidget *alerts = make_alerts_surface(345, 353);
  put(fixed, alerts, 690, 677);
  alerts_start([alerts] { gtk_widget_queue_draw(alerts); });

  // Sketches
  char sketchbuf[128] = {0};
  snprintf(sketchbuf, 128, "%s/designs/priv-main-1.png",
           get_attr_str("ASSET_PATH"));
  put(fixed, make_image_surface(345, 354, sketchbuf), 336, 677);

  // Brightness
  float *brightness_level = (float *)malloc(sizeof(float));
  *brightness_level = 0;
  GtkWidget *brightness = make_hslider(
      415, 75, nullptr, nullptr, [](float v, void *) { backlight_set(v); });
  GtkWidget *brightness_info = make_brightness_info(brightness_level);
  put(fixed, brightness, 910, 44);
  put(fixed, brightness_info, 1335, 44);

  backlight_start([brightness](float v) { slider_sync(brightness, v); },
                  [brightness_info, brightness_level](float v) {
                    *brightness_level = v;
                    gtk_widget_queue_draw(brightness_info);
                  });

  // Buttons
  static LedButton strip_btn{0, "led strip"};
  static LedButton lamp_btn{1, "led lamp"};
  put(fixed, make_button(" led strip", 245, 50, 14, 0.0, open_led, &strip_btn),
      910, 129);
  put(fixed, make_button(" led lamp", 245, 50, 14, 0.0, open_led, &lamp_btn),
      910, 189);

  GtkWidget *findmy = make_findmy();
  put(fixed, findmy, 1165, 129);
  findmy_start([findmy]() { gtk_widget_queue_draw(findmy); });

  put(fixed, make_button(" launcher", 245, 50, 14, 0.0, quit_press, nullptr),
      1165, 189);
  put(fixed,
      make_button(" viewer", 245, 50, 14, 0.0, nav_press,
                  GINT_TO_POINTER(SCREEN_VIEWER)),
      655, 189);

  // Shell controls
  GtkWidget *logs = make_logs();
  put(fixed, logs, 50, 915);

  GtkWidget *shell = make_shell();
  put(fixed, shell, 50, 976);
  shell_start([shell, logs]() {
    gtk_widget_queue_draw(shell);
    gtk_widget_queue_draw(logs);
  });

  return fixed;
}

} // namespace ui
