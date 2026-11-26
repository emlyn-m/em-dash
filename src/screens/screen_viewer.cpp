#include "config.hpp"
#include "doc/doc.hpp"
#include "screens/nav.hpp"
#include "screens/screens.hpp"
#include "theme.hpp"
#include "widgets/common.hpp"
#include "widgets/widgets.hpp"

#include <cstring>

namespace ui {

namespace {

constexpr int PAGE_X = 370, PAGE_Y = 30, PAGE_W = 1040, PAGE_H = 1020;

GtkWidget *g_viewers = nullptr;

gboolean draw_backdrop(GtkWidget *w, GdkEventExpose *, gpointer) {
  cairo_t *cr = gdk_cairo_create(w->window);
  paint_dots(cr, w->allocation.width, w->allocation.height);

  set_rgb(cr, BLACK);
  cairo_rectangle(cr, 330, 30, 10, 1020);
  cairo_fill(cr);

  cairo_destroy(cr);
  return TRUE;
}

GtkWidget *make_backdrop() {
  GtkWidget *a = gtk_drawing_area_new();
  gtk_widget_set_size_request(a, SCREEN_W, SCREEN_H);
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_backdrop), nullptr);
  return a;
}

gboolean draw_info(GtkWidget *w, GdkEventExpose *, gpointer) {
  const Doc &d = doc_state();
  const int W = w->allocation.width;

  cairo_t *cr = detail::begin_paint(w);
  paint_dots_at(cr, W, w->allocation.height, w->allocation.x, w->allocation.y);

  const char *name = d.path.empty() ? "no document" : d.path.c_str();
  if (const char *slash = strrchr(name, '/'))
    name = slash + 1;
  cairo_save(cr);
  cairo_rectangle(cr, 0, 0, W, 40);
  cairo_clip(cr);
  draw_text(cr, 0, 0, W, 40, BLACK, name, 20, PANGO_WEIGHT_BOLD, 0.0, 0.5);
  cairo_restore(cr);

  if (d.page_count > 0) {
    char buf[32];
    snprintf(buf, sizeof buf, "%d/%d", d.page + 1, d.page_count);
    draw_text(cr, 0, 50, W, 60, BLACK, buf, 48, PANGO_WEIGHT_BOLD, 0.0, 0.5);
  }
  if (d.loading)
    draw_text(cr, 0, 115, W, 20, MUTED, "rendering...", 14, PANGO_WEIGHT_BOLD,
              0.0, 0.5);

  cairo_destroy(cr);
  return TRUE;
}

gboolean draw_pull(GtkWidget *w, GdkEventExpose *, gpointer) {
  const Doc &d = doc_state();
  const int W = w->allocation.width, H = w->allocation.height;
  cairo_t *cr = detail::begin_paint(w);

  if (d.fetching) {
    paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);
    draw_text(cr, 0, 0, W, H, BLACK, "pulling...", 14, PANGO_WEIGHT_BOLD, 1.0,
              0.5);
  } else {
    set_rgb(cr, BLACK);
    cairo_paint(cr);
    draw_text(cr, 12, 0, W - 24, H, WHITE, "pull", 14, PANGO_WEIGHT_BOLD, 0.0,
              0.5);
    if (d.fetch_failed)
      draw_text(cr, 12, 0, W - 24, H, WHITE, ":(", 14, PANGO_WEIGHT_BOLD, 1.0,
                0.5);
  }

  cairo_destroy(cr);
  return TRUE;
}

gboolean pull_press(GtkWidget *, GdkEventButton *, gpointer) {
  if (const char *path = get_attr_str("VIEWER_TMPDOC_PATH"))
    doc_fetch(path);
  return TRUE;
}

void on_shown(GtkWidget *, gpointer) {
  if (!doc_state().path.empty()) {
    return;
  }
  const char *path = get_attr_str("VIEWER_TMPDOC_PATH");
  if (path) {
    viewer_set_target(path);
  }
}

} // namespace

GtkWidget *build_viewer_screen() {
  GtkWidget *fixed = gtk_fixed_new();
  auto put = [fixed](GtkWidget *child, int x, int y) {
    gtk_fixed_put(GTK_FIXED(fixed), child, x, y);
  };

  put(make_backdrop(), 0, 0);
  put(make_text_button("<--", 144, 31, 24, BLACK, nav_press,
                       GINT_TO_POINTER(SCREEN_MAIN)),
      30, 30);

  GtkWidget *pull = detail::new_area(120, 31);
  g_signal_connect(pull, "expose-event", G_CALLBACK(draw_pull), nullptr);
  detail::make_clickable(pull, pull_press, nullptr);
  put(pull, 190, 30);

  GtkWidget *info = detail::new_area(280, 140);
  g_signal_connect(info, "expose-event", G_CALLBACK(draw_info), nullptr);
  put(info, 30, 100);

  GtkWidget *views[N_DOC_KINDS];
  views[DOC_PAGED] = make_raster_view(PAGE_W, PAGE_H, mupdf_page);
  views[DOC_TEXT] = make_text_view(PAGE_W, PAGE_H);
  views[DOC_IMAGE] = make_raster_view(PAGE_W, PAGE_H, image_raster);

  g_viewers = gtk_notebook_new();
  gtk_notebook_set_show_tabs(GTK_NOTEBOOK(g_viewers), FALSE);
  gtk_notebook_set_show_border(GTK_NOTEBOOK(g_viewers), FALSE);
  for (GtkWidget *v : views)
    gtk_notebook_append_page(GTK_NOTEBOOK(g_viewers), v, nullptr);
  put(g_viewers, PAGE_X, PAGE_Y);

  doc_start(PAGE_W, PAGE_H, [info, pull] {
    if (doc_state().kind != DOC_NONE)
      gtk_notebook_set_current_page(GTK_NOTEBOOK(g_viewers), doc_state().kind);
    gtk_widget_queue_draw(g_viewers);
    gtk_widget_queue_draw(info);
    gtk_widget_queue_draw(pull);
  });

  g_signal_connect(fixed, "map", G_CALLBACK(on_shown), nullptr);
  return fixed;
}

void viewer_set_target(const char *path) { doc_open(path); }

} // namespace ui
