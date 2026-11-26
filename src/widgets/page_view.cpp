#include "doc/doc.hpp"
#include "widgets/common.hpp"
#include "widgets/widgets.hpp"

namespace ui {

namespace {

gboolean draw_page_view(GtkWidget *w, GdkEventExpose *, gpointer) {
  const Doc &d = doc_state();
  const DocPage &p = d.rendered;
  const int W = w->allocation.width, H = w->allocation.height;

  cairo_t *cr = detail::begin_paint(w);
  paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);

  if (p.bgrx) {
    const int x = (W - p.w) / 2, y = (H - p.h) / 2;
    cairo_surface_t *img = cairo_image_surface_create_for_data(
        const_cast<unsigned char *>(p.bgrx->data()), CAIRO_FORMAT_RGB24, p.w,
        p.h, p.w * 4);
    cairo_set_source_surface(cr, img, x, y);
    cairo_paint(cr);
    cairo_surface_destroy(img);

    set_rgb(cr, BLACK);
    cairo_set_line_width(cr, 2);
    cairo_rectangle(cr, x - 1, y - 1, p.w + 2, p.h + 2);
    cairo_stroke(cr);
  } else if (d.failed) {
    set_rgb(cr, BLACK);
    cairo_rectangle(cr, (W - 100) / 2.0, (H - 26) / 2.0, 100, 26);
    cairo_fill(cr);
    draw_text(cr, 0, 0, W, H, WHITE, "!EDOC", 20, PANGO_WEIGHT_BOLD, 0.5, 0.5);
  } else {
    draw_text(cr, 0, 0, W, H, BLACK,
              d.loading ? "loading..." : "no document", 20, PANGO_WEIGHT_BOLD,
              0.5, 0.5);
  }

  cairo_destroy(cr);
  return TRUE;
}

gboolean page_view_press(GtkWidget *w, GdkEventButton *e, gpointer) {
  const int page = doc_state().page;
  doc_goto(e->x < w->allocation.width / 3 ? page - 1 : page + 1);
  return TRUE;
}

} // namespace

GtkWidget *make_page_view(int w, int h) {
  GtkWidget *a = detail::new_area(w, h);
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_page_view), nullptr);
  detail::make_clickable(a, page_view_press, nullptr);
  return a;
}

} // namespace ui
