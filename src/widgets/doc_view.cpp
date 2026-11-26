#include "doc/doc.hpp"
#include "doc/text.hpp"
#include "widgets/common.hpp"
#include "widgets/widgets.hpp"

namespace ui {

namespace {

constexpr double SCROLL_STEP = 1. / 3.;

void paint_error(cairo_t *cr, int x, int y, int W, int H, const char *msg,
                 int box_w) {
  set_rgb(cr, BLACK);
  cairo_rectangle(cr, x + (W - box_w) / 2.0, y + (H - 26) / 2.0, box_w, 26);
  cairo_fill(cr);
  draw_text(cr, x, y, W, H, WHITE, msg, 20, PANGO_WEIGHT_BOLD, 0.5, 0.5);
}

void paint_status(cairo_t *cr, int W, int H) {
  const Doc &d = doc_state();
  if (d.unsupported) {
    paint_error(cr, 0, 0, W, H, "!ESUPPORT", 130);
  } else if (d.failed) {
    paint_error(cr, 0, 0, W, H, "!EDOC", 100);
  } else {
    draw_text(cr, 0, 0, W, H, BLACK, d.rendering ? "loading..." : "no document",
              20, PANGO_WEIGHT_BOLD, 0.5, 0.5);
  }
}

void paint_raster(cairo_t *cr, const Raster &p, int x, int y) {
  if (!p.bgrx) {
    set_rgb(cr, WHITE);
    cairo_rectangle(cr, x, y, p.w, p.h);
    cairo_fill(cr);
    paint_error(cr, x, y, p.w, p.h, "!EPAGE", 110);
    return;
  }
  cairo_surface_t *img = cairo_image_surface_create_for_data(
      const_cast<unsigned char *>(p.bgrx->data()), CAIRO_FORMAT_RGB24, p.w, p.h,
      p.w * 4);
  cairo_set_source_surface(cr, img, x, y);
  cairo_paint(cr);
  cairo_surface_destroy(img);
}

gboolean draw_raster_view(GtkWidget *w, GdkEventExpose *, gpointer src) {
  const Raster &p = reinterpret_cast<RasterSource>(src)();
  const int W = w->allocation.width, H = w->allocation.height;

  cairo_t *cr = detail::begin_paint(w);
  paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);

  if (p.bgrx)
    paint_raster(cr, p, (W - p.w) / 2, (H - p.h) / 2);
  else
    paint_status(cr, W, H);

  cairo_destroy(cr);
  return TRUE;
}

gboolean draw_strip_view(GtkWidget *w, GdkEventExpose *, gpointer) {
  const Doc &d = doc_state();
  const Strip &s = mupdf_strip();
  const int W = w->allocation.width, H = w->allocation.height;

  cairo_t *cr = detail::begin_paint(w);
  paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);

  bool drawn = false;
  const int top = d.page - s.first;
  const int n = static_cast<int>(s.pages.size());
  int y = top >= 0 && top < n
              ? -static_cast<int>(d.scroll * (s.pages[top].h + Strip::GAP))
              : 0;
  for (int i = top; y < H && i >= 0 && i < n; i++) {
    const Raster &p = s.pages[i];
    paint_raster(cr, p, (W - p.w) / 2, y);
    y += p.h + Strip::GAP;
    drawn = true;
  }
  if (!drawn)
    paint_status(cr, W, H);

  cairo_destroy(cr);
  return TRUE;
}

gboolean draw_text_view(GtkWidget *w, GdkEventExpose *, gpointer) {
  std::string_view body = text_window();
  const int W = w->allocation.width, H = w->allocation.height;

  cairo_t *cr = detail::begin_paint(w);
  paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);

  if (body.empty()) {
    paint_status(cr, W, H);
  } else {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_new();
    pango_font_description_set_family(desc, FONT_FAMILY);
    pango_font_description_set_absolute_size(desc, TEXT_PX * PANGO_SCALE);
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);
    pango_layout_set_text(layout, body.data(), body.size());

    cairo_rectangle(cr, TEXT_PAD, TEXT_PAD, W - 2 * TEXT_PAD, H - 2 * TEXT_PAD);
    cairo_clip(cr);
    set_rgb(cr, BLACK);
    cairo_move_to(cr, TEXT_PAD, TEXT_PAD);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
  }

  cairo_destroy(cr);
  return TRUE;
}

gboolean doc_view_press(GtkWidget *w, GdkEventButton *e, gpointer) {
  const int page = doc_state().page;
  doc_goto(e->x < w->allocation.width / 3 ? page - 1 : page + 1);
  return TRUE;
}

gboolean scroll_press(GtkWidget *w, GdkEventButton *e, gpointer) {
  // Quick taps also emit GDK_2BUTTON_PRESS, which would double-step.
  if (e->type != GDK_BUTTON_PRESS)
    return TRUE;
  const int step = w->allocation.height * SCROLL_STEP;
  doc_scroll(e->y < w->allocation.height / 3 ? -step : step);
  return TRUE;
}

} // namespace

GtkWidget *make_raster_view(int w, int h, RasterSource src) {
  GtkWidget *a = detail::new_area(w, h);
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_raster_view),
                   reinterpret_cast<gpointer>(src));
  detail::make_clickable(a, doc_view_press, nullptr);
  return a;
}

GtkWidget *make_strip_view(int w, int h) {
  GtkWidget *a = detail::new_area(w, h);
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_strip_view), nullptr);
  gtk_widget_add_events(a, GDK_BUTTON_PRESS_MASK);
  g_signal_connect(a, "button-press-event", G_CALLBACK(scroll_press), nullptr);
  return a;
}

GtkWidget *make_text_view(int w, int h) {
  GtkWidget *a = detail::new_area(w, h);
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_text_view), nullptr);
  gtk_widget_add_events(a, GDK_BUTTON_PRESS_MASK);
  g_signal_connect(a, "button-press-event", G_CALLBACK(scroll_press), nullptr);
  return a;
}

} // namespace ui
