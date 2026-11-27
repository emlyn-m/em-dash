#include "doc/doc.hpp"
#include "widgets/common.hpp"
#include "widgets/widgets.hpp"

namespace ui {

namespace {

constexpr int TEXT_PAD = 40;
constexpr double TEXT_PX = 20;

void paint_status(cairo_t *cr, int W, int H) {
  const Doc &d = doc_state();
  if (d.failed) {
    set_rgb(cr, BLACK);
    cairo_rectangle(cr, (W - 100) / 2.0, (H - 26) / 2.0, 100, 26);
    cairo_fill(cr);
    draw_text(cr, 0, 0, W, H, WHITE, "!EDOC", 20, PANGO_WEIGHT_BOLD, 0.5, 0.5);
  } else {
    draw_text(cr, 0, 0, W, H, BLACK, d.rendering ? "loading..." : "no document",
              20, PANGO_WEIGHT_BOLD, 0.5, 0.5);
  }
}

gboolean draw_raster_view(GtkWidget *w, GdkEventExpose *, gpointer src) {
  const Raster &p = reinterpret_cast<RasterSource>(src)();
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
  } else {
    paint_status(cr, W, H);
  }

  cairo_destroy(cr);
  return TRUE;
}

gboolean draw_text_view(GtkWidget *w, GdkEventExpose *, gpointer) {
  const std::string &body = text_body();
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
    pango_layout_set_width(layout, (W - 2 * TEXT_PAD) * PANGO_SCALE);
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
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

} // namespace

GtkWidget *make_raster_view(int w, int h, RasterSource src) {
  GtkWidget *a = detail::new_area(w, h);
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_raster_view),
                   reinterpret_cast<gpointer>(src));
  detail::make_clickable(a, doc_view_press, nullptr);
  return a;
}

GtkWidget *make_text_view(int w, int h) {
  GtkWidget *a = detail::new_area(w, h);
  g_signal_connect(a, "expose-event", G_CALLBACK(draw_text_view), nullptr);
  detail::make_clickable(a, doc_view_press, nullptr);
  return a;
}

} // namespace ui
