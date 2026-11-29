#include "cairo.h"
#include "config.hpp"
#include "doc/doc.hpp"
#include "doc/image.hpp"
#include "doc/mupdf.hpp"
#include "doc/text.hpp"
#include "glib-object.h"
#include "glibconfig.h"
#include "pango/pango-font.h"
#include "screens/nav.hpp"
#include "screens/screens.hpp"
#include "theme.hpp"
#include "widgets/common.hpp"
#include "widgets/widgets.hpp"
#include <cmath>
#include <cstring>
#include <ctime>

namespace ui {

namespace {

constexpr int PAGE_X = 370, PAGE_Y = 30, PAGE_W = 1040, PAGE_H = 1020,
              META_INSET = 4;

GtkWidget *g_viewers = nullptr;

gboolean draw_backdrop(GtkWidget *w, GdkEventExpose *, gpointer) {
  cairo_t *cr = gdk_cairo_create(w->window);
  paint_dots(cr, w->allocation.width, w->allocation.height);

  set_rgb(cr, BLACK);
  cairo_rectangle(cr, 330, 30, 2, 1020);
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

void draw_info_unsupported(GtkWidget *w, cairo_t *cr) {
  draw_text(cr, 0, 20, w->allocation.width, 40, BLACK, "!EUNSUPPORTED", 20,
            PANGO_WEIGHT_BOLD, 0.0, 0.5);
}

void draw_meta_entry(cairo_t *cr, const char *title, std::string element,
                     int *y_off, int W, int chW) {
  char elembuf[element.length() + 1];
  memset(elembuf, 0, element.length() + 1);
  int elembuf_size = element.find('\0');
  if (elembuf_size < 0)
    elembuf_size = element.length();

  memcpy(elembuf, element.c_str(), element.length());
  if (elembuf[0] == 0)
    return;

  draw_text(cr, 0, *y_off, W - META_INSET, 20, MUTED, title, 16,
            PANGO_WEIGHT_BOLD, 0.0, 0.5);
  *y_off += 20;

  int line_length = ((W - 2 * META_INSET)) / (chW);
  int lines = ceil(((float)elembuf_size) / ((float)line_length));
  fflush(stdout);
  for (int i = 0; i < lines; i++) {
    char swp;
    if ((i + 1) * line_length < elembuf_size) {
      swp = elembuf[(i + 1) * line_length];
      elembuf[(i + 1) * line_length] = 0;
    }

    draw_text(cr, META_INSET, *y_off, W - 2 * META_INSET, 19, BLACK,
              elembuf + i * line_length, 16, PANGO_WEIGHT_NORMAL, 0.0, 0.5);
    *y_off += 19;

    if ((i + 1) * line_length < elembuf_size) {
      elembuf[(i + 1) * line_length] = swp;
    }
  }
  *y_off += 10;
}

void draw_info_document(GtkWidget *w, cairo_t *cr) {
  int W = w->allocation.width;

  Doc doc = doc_state();
  MupdfMeta *meta = (MupdfMeta *)doc.metadata;
  if (meta == nullptr || meta->kind != DocKind::DOC_PAGED)
    return;

  cairo_text_extents_t extents;
  cairo_save(cr);
  cairo_select_font_face(cr, FONT_FAMILY, CAIRO_FONT_SLANT_NORMAL,
                         CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(cr, 16);
  cairo_text_extents(cr, "a", &extents);
  cairo_restore(cr);
  int chW = extents.x_advance;
  int y_off = 0;

  char buf[128] = {0};
  draw_meta_entry(cr, "format", meta->format, &y_off, W, chW);
  draw_meta_entry(cr, "title", meta->document_title, &y_off, W, chW);
  snprintf(buf, 128, "%d | %d", doc.page + 1, doc.page_count);
  draw_meta_entry(cr, "page", buf, &y_off, W, chW);
  snprintf(buf, 128, "(%.1f%%)",
           100 * ((float)doc.page + (float)doc.scroll) / (float)doc.page_count);
  draw_text(cr, 0, y_off - 29, W, 19, MUTED, buf, 16, PANGO_WEIGHT_BOLD, 1.0,
            0.5);
  draw_meta_entry(cr, "author", meta->author, &y_off, W, chW);
  draw_meta_entry(cr, "subject", meta->subject, &y_off, W, chW);
  draw_meta_entry(cr, "keywords", meta->keywords, &y_off, W, chW);
  draw_meta_entry(cr, "creator", meta->creator, &y_off, W, chW);
  draw_meta_entry(cr, "producer", meta->producer, &y_off, W, chW);
  struct tm *tm = gmtime(&meta->created_at);
  strftime(buf, 128, "%-d/%-m/%Y %I:%M%p UTC", tm);
  draw_meta_entry(cr, "created", buf, &y_off, W, chW);
  tm = gmtime(&meta->modified_at);
  strftime(buf, 128, "%-d/%-m/%Y %I:%M%p UTC", tm);
  draw_meta_entry(cr, "modified", buf, &y_off, W, chW);
}

void draw_info_text(GtkWidget *w, cairo_t *cr) {
  int W = w->allocation.width;
  Doc doc = doc_state();
  TextMeta *meta = (TextMeta *)doc.metadata;
  if (meta == nullptr || meta->kind != DocKind::DOC_TEXT)
    return;

  cairo_text_extents_t extents;
  cairo_save(cr);
  cairo_select_font_face(cr, FONT_FAMILY, CAIRO_FONT_SLANT_NORMAL,
                         CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(cr, 16);
  cairo_text_extents(cr, "a", &extents);
  cairo_restore(cr);
  int chW = extents.x_advance;
  int y_off = 0;

  char buf[128] = {0};
  snprintf(buf, 128, "%d | %d", doc.page + 1, doc.page_count);
  draw_meta_entry(cr, "line", buf, &y_off, W, chW);
  snprintf(buf, 128, "(%.1f%%)",
           100 * ((float)doc.page + (float)doc.scroll) / (float)doc.page_count);
  draw_text(cr, 0, y_off - 29, W, 19, MUTED, buf, 16, PANGO_WEIGHT_BOLD, 1.0,
            0.5);
  const char *enc;
  switch (meta->enc) {
  case ui::TextEncoding::ENC_UNKNOWN:
    enc = "unknown";
    break;
  case ui::TextEncoding::ENC_ASCII:
    enc = "ASCII";
    break;
  case ui::TextEncoding::ENC_UTF8_BOM:
    enc = "UTF-8";
    break;
  case ui::TextEncoding::ENC_UTF8:
    enc = "UTF-8 (assumed)";
    break;
  case ui::TextEncoding::ENC_UTF16_LE_BOM:
    enc = "UTF-16 (LE)";
    break;
  case ui::TextEncoding::ENC_UTF16_BE_BOM:
    enc = "UTF-16 (BE)";
    break;
  case ui::TextEncoding::ENC_UTF16:
    enc = "UTF-16 (assumed)";
    break;
  }
  draw_meta_entry(cr, "original encoding", enc, &y_off, W, chW);

  snprintf(buf, 128, "%ld chars", meta->true_length);
  draw_meta_entry(cr, "length", buf, &y_off, W, chW);

  snprintf(buf, 128, "%.2f %sB",
           (meta->length - 1) >= 1 << 30
               ? ((float)meta->length - 1) / ((float)(1 << 30))
           : (meta->length - 1) >= 1 << 20
               ? ((float)meta->length - 1) / ((float)(1 << 20))
           : (meta->length - 1) >= 1 << 10
               ? ((float)meta->length - 1) / ((float)(1 << 10))
               : (float)meta->length - 1,
           (meta->length - 1) >= (1 << 30)   ? "Gi"
           : (meta->length - 1) >= (1 << 20) ? "Mi"
           : (meta->length - 1) >= (1 << 10) ? "Ki"
                                             : "");
  draw_meta_entry(cr, "size", buf, &y_off, W, chW);
}

void draw_info_image(GtkWidget *w, cairo_t *cr) {
  Doc doc = doc_state();
  ImageMeta *meta = (ImageMeta *)doc.metadata;
  draw_text(cr, 0, 20, w->allocation.width, 40, BLACK, "[todo: infoimg]", 20,
            PANGO_WEIGHT_BOLD, 0.0, 0.5);
  if (meta == nullptr || meta->kind != DocKind::DOC_IMAGE)
    return;

  char buf[128] = {0};
  const char *format;
  switch (meta->format) {
  case FORMAT_PNG:
    format = "PNG";
    break;
  case FORMAT_JPEG:
    format = "JPEG";
    break;
  case FORMAT_AVIF:
    format = "AVIF";
    break;
  case FORMAT_WEBP:
    format = "WEBP";
    break;
  case FORMAT_JXL_NAKED:
    format = "JPEG XL (unboxed)";
    break;
  case FORMAT_JXL:
    format = "JPEG XL (ISOBMFF)";
    break;
  case FORMAT_UNKNOWN:
    format = "unknown";
    break;
  }
  snprintf(buf, 128, "file format: %s\n", format);
  draw_text(cr, META_INSET, 70, w->allocation.width - 2 * META_INSET, 30, BLACK,
            buf, 15, PANGO_WEIGHT_NORMAL, 0.0, 0.5);
}

gboolean draw_info(GtkWidget *w, GdkEventExpose *, gpointer) {
  const Doc &d = doc_state();
  const int W = w->allocation.width;

  cairo_t *cr = detail::begin_paint(w);
  paint_dots_at(cr, W, w->allocation.height, w->allocation.x, w->allocation.y);

  switch (d.kind) {
  case DOC_PAGED:
    draw_info_document(w, cr);
    break;
  case DOC_TEXT:
    draw_info_text(w, cr);
    break;
  case DOC_IMAGE:
    draw_info_image(w, cr);
    break;
  case DOC_NONE:
    if (d.unsupported)
      draw_info_unsupported(w, cr);
    break;
  case N_DOC_KINDS:
    break;
  }

  cairo_destroy(cr);
  return TRUE;
}

gboolean draw_pull(GtkWidget *w, GdkEventExpose *, gpointer idx_gp) {
  const Doc &d = doc_state();
  long idx = GPOINTER_TO_INT(idx_gp);
  const int W = w->allocation.width, H = w->allocation.height;
  cairo_t *cr = detail::begin_paint(w);

  if (d.rendering) {
    paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);
    if (idx == 0)
      draw_text(cr, 0, 0, W, H, BLACK, "rendering...", 14, PANGO_WEIGHT_BOLD,
                1.0, 0.5);
  } else if (d.fetching) {
    paint_dots_at(cr, W, H, w->allocation.x, w->allocation.y);
    if (idx == 0)
      draw_text(cr, 0, 0, W, H, BLACK, "pulling...", 14, PANGO_WEIGHT_BOLD, 1.0,
                0.5);
  } else {
    set_rgb(cr, BLACK);
    cairo_paint(cr);
    draw_text(cr, 12, 0, W - 24, H, WHITE,
              get_attr_str_indexed("VIEWER_ID", idx), 14, PANGO_WEIGHT_BOLD,
              0.0, 0.5);
    if (d.fetch_failed)
      draw_text(cr, 12, 0, W - 24, H, WHITE, ":(", 14, PANGO_WEIGHT_BOLD, 1.0,
                0.5);
  }

  cairo_destroy(cr);
  return TRUE;
}

gboolean pull_press(GtkWidget *, GdkEventButton *, gpointer idx_gp) {
  int idx = GPOINTER_TO_INT(idx_gp);
  if (const char *path = get_attr_str("VIEWER_TMPDOC_PATH"))
    doc_fetch(path, get_attr_str_indexed("VIEWER_IP", idx),
              (int)get_attr_long_indexed("VIEWER_PORT", idx));
  return TRUE;
}

void on_shown(GtkWidget *, gpointer) {
  if (doc_state().kind != DOC_NONE) {
    return;
  }
  const char *path = get_attr_str("VIEWER_TMPDOC_PATH");
  if (path) {
    viewer_set_target(path);
  }
}

} // namespace

GtkWidget *build_viewer_screen() {
  // clear viewer cache
  char cache_clear[256] = {0};
  snprintf(cache_clear, 256, "rm -rf %s", get_attr_str("VIEWER_TMPDOC_PATH"));
  system(cache_clear);
  GtkWidget *fixed = gtk_fixed_new();
  auto put = [fixed](GtkWidget *child, int x, int y) {
    gtk_fixed_put(GTK_FIXED(fixed), child, x, y);
  };

  put(make_backdrop(), 0, 0);
  put(make_text_button("<--", 144, 31, 24, BLACK, nav_press,
                       GINT_TO_POINTER(SCREEN_MAIN)),
      30, 30);

  GtkWidget *pull_views[100] = {0};
  int pv_idx = 0;
  for (int i = 0; i < get_attr_long("VIEWER_NUM_TARGETS"); i++) {
    GtkWidget *target = detail::new_area(120, 40);
    g_signal_connect(target, "expose-event", G_CALLBACK(draw_pull),
                     GINT_TO_POINTER(i));
    detail::make_clickable(target, pull_press, GINT_TO_POINTER(i));
    put(target, 190, 1010 - 50 * i);
    pull_views[pv_idx++] = target;
  }

  GtkWidget *info = detail::new_area(280, 600);
  g_signal_connect(info, "expose-event", G_CALLBACK(draw_info), nullptr);
  put(info, 30, 100);

  GtkWidget *views[N_DOC_KINDS];
  views[DOC_PAGED] = make_strip_view(PAGE_W, PAGE_H);
  views[DOC_TEXT] = make_text_view(PAGE_W, PAGE_H);
  views[DOC_IMAGE] = make_raster_view(PAGE_W, PAGE_H, image_raster);

  g_viewers = gtk_notebook_new();
  gtk_notebook_set_show_tabs(GTK_NOTEBOOK(g_viewers), FALSE);
  gtk_notebook_set_show_border(GTK_NOTEBOOK(g_viewers), FALSE);
  for (GtkWidget *v : views)
    gtk_notebook_append_page(GTK_NOTEBOOK(g_viewers), v, nullptr);
  put(g_viewers, PAGE_X, PAGE_Y);

  doc_start(PAGE_W, PAGE_H, [info, pv_idx, pull_views] {
    if (doc_state().kind != DOC_NONE)
      gtk_notebook_set_current_page(GTK_NOTEBOOK(g_viewers), doc_state().kind);
    gtk_widget_queue_draw(g_viewers);
    gtk_widget_queue_draw(info);
    for (int i = 0; i < pv_idx; i++) {
      gtk_widget_queue_draw(pull_views[i]);
    }
  });

  g_signal_connect(fixed, "map", G_CALLBACK(on_shown), nullptr);
  return fixed;
}

void viewer_set_target(const char *path) { doc_open(path); }

} // namespace ui
