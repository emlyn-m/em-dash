#include "config.hpp"
#include "doc/doc.hpp"
#include "doc/image.hpp"
#include "doc/mupdf.hpp"
#include "doc/text.hpp"
#include "screens/nav.hpp"
#include "screens/screens.hpp"
#include "theme.hpp"
#include "widgets/common.hpp"
#include "widgets/widgets.hpp"
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string>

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

void snprintf_filesize(char *buf, int n, int size_bytes) {
  snprintf(buf, 128, "%.2f %sB",
           (size_bytes - 1) >= 1 << 30
               ? ((float)size_bytes - 1) / ((float)(1 << 30))
           : (size_bytes - 1) >= 1 << 20
               ? ((float)size_bytes - 1) / ((float)(1 << 20))
           : (size_bytes - 1) >= 1 << 10
               ? ((float)size_bytes - 1) / ((float)(1 << 10))
               : (float)size_bytes - 1,
           (size_bytes - 1) >= (1 << 30)   ? "Gi"
           : (size_bytes - 1) >= (1 << 20) ? "Mi"
           : (size_bytes - 1) >= (1 << 10) ? "Ki"
                                           : "");
}

void draw_meta_entry(cairo_t *cr, const char *title, const std::string &element,
                     int *y_off, int W, int ch_w) {
  if (element.empty())
    return;

  draw_text(cr, 0, *y_off, W - META_INSET, 20, MUTED, title, 16,
            PANGO_WEIGHT_BOLD, 0.0, 0.5);
  *y_off += 20;

  const size_t line_length = std::max(1, (W - 2 * META_INSET) / ch_w);
  for (size_t i = 0; i < element.size(); i += line_length) {
    draw_text(cr, META_INSET, *y_off, W - 2 * META_INSET, 19, BLACK,
              element.substr(i, line_length).c_str(), 16, PANGO_WEIGHT_NORMAL,
              0.0, 0.5);
    *y_off += 19;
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
  int ch_w = extents.x_advance;
  int y_off = 0;

  char buf[128] = {0};
  draw_meta_entry(cr, "format", meta->format, &y_off, W, ch_w);
  snprintf_filesize(buf, 128, meta->size_bytes);
  draw_meta_entry(cr, "size", buf, &y_off, W, ch_w);
  draw_meta_entry(cr, "title", meta->document_title, &y_off, W, ch_w);
  snprintf(buf, 128, "%d | %d", doc.page + 1, doc.page_count);
  draw_meta_entry(cr, "page", buf, &y_off, W, ch_w);
  snprintf(buf, 128, "(%.1f%%)",
           100 * ((float)doc.page + (float)doc.scroll) / (float)doc.page_count);
  draw_text(cr, 0, y_off - 29, W, 19, MUTED, buf, 16, PANGO_WEIGHT_BOLD, 1.0,
            0.5);
  draw_meta_entry(cr, "author", meta->author, &y_off, W, ch_w);
  draw_meta_entry(cr, "subject", meta->subject, &y_off, W, ch_w);
  draw_meta_entry(cr, "keywords", meta->keywords, &y_off, W, ch_w);
  draw_meta_entry(cr, "creator", meta->creator, &y_off, W, ch_w);
  draw_meta_entry(cr, "producer", meta->producer, &y_off, W, ch_w);
  if (meta->created_at) {
    strftime(buf, 128, "%-d/%-m/%Y %I:%M%p UTC", gmtime(&meta->created_at));
    draw_meta_entry(cr, "created", buf, &y_off, W, ch_w);
  }
  if (meta->modified_at) {
    strftime(buf, 128, "%-d/%-m/%Y %I:%M%p UTC", gmtime(&meta->modified_at));
    draw_meta_entry(cr, "modified", buf, &y_off, W, ch_w);
  }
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
  int ch_w = extents.x_advance;
  int y_off = 0;

  char buf[128] = {0};
  snprintf(buf, 128, "%d | %d", doc.page + 1, doc.page_count);
  draw_meta_entry(cr, "line", buf, &y_off, W, ch_w);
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
  draw_meta_entry(cr, "original encoding", enc, &y_off, W, ch_w);

  snprintf(buf, 128, "%ld chars", meta->true_length);
  draw_meta_entry(cr, "length", buf, &y_off, W, ch_w);
  snprintf_filesize(buf, 128, meta->size_bytes);
  draw_meta_entry(cr, "size", buf, &y_off, W, ch_w);
}

void draw_info_image(GtkWidget *w, cairo_t *cr) {
  int W = w->allocation.width;
  Doc doc = doc_state();
  ImageMeta *meta = (ImageMeta *)doc.metadata;
  if (meta == nullptr || meta->kind != DocKind::DOC_IMAGE)
    return;

  cairo_text_extents_t extents;
  cairo_save(cr);
  cairo_select_font_face(cr, FONT_FAMILY, CAIRO_FONT_SLANT_NORMAL,
                         CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(cr, 16);
  cairo_text_extents(cr, "a", &extents);
  cairo_restore(cr);
  int ch_w = extents.x_advance;
  int y_off = 0;
  char buf[128] = {0};
  draw_meta_entry(cr, "format", format_name(meta->format), &y_off, W, ch_w);

  snprintf_filesize(buf, 128, meta->size_bytes);
  draw_meta_entry(cr, "size", buf, &y_off, W, ch_w);

  if (doc.unsupported)
    return;

  snprintf(buf, 128, "%dx%d px", meta->w_px, meta->h_px);
  draw_meta_entry(cr, "dimensions", buf, &y_off, W, ch_w);

  if (meta->fieldmask & META_HAS_DOCNAME)
    draw_meta_entry(cr, "doc name", meta->document_name, &y_off, W, ch_w);
  if (meta->fieldmask & META_HAS_RESOLUTION) {
    snprintf(buf, 128, "%.1lf × %.1lf PPI", meta->res_x_ppi, meta->res_y_ppi);
    draw_meta_entry(cr, "resolution", buf, &y_off, W, ch_w);
  }
  if (meta->fieldmask & (META_HAS_CAMMAKE | META_HAS_CAMMODEL)) {
    snprintf(buf, 128, "%s (%s)",
             meta->fieldmask & META_HAS_CAMMAKE ? meta->camera_make.c_str()
                                                : "no make",
             meta->fieldmask & META_HAS_CAMMODEL ? meta->camera_model.c_str()
                                                 : "[no model]");
    draw_meta_entry(cr, "camera", buf, &y_off, W, ch_w);
  }
  if (meta->fieldmask & (META_HAS_LENSMAKE | META_HAS_LENSMODEL)) {
    snprintf(buf, 128, "%s (%s)",
             meta->fieldmask & META_HAS_LENSMAKE ? meta->lens_make.c_str()
                                                 : "no make",
             meta->fieldmask & META_HAS_LENSMODEL ? meta->lens_model.c_str()
                                                  : "[no model]");
    draw_meta_entry(cr, "lens", buf, &y_off, W, ch_w);
  }
  if (meta->fieldmask & META_HAS_FOCALLENGTH) {
    snprintf(buf, 128, "%umm", meta->focal_length_35mm);
    draw_meta_entry(cr, "focal length (35mm equiv)", buf, &y_off, W, ch_w);
  }
  if (meta->fieldmask & META_HAS_CREATED) {
    struct tm *tp = gmtime(&meta->created_at);
    strftime(buf, 128, "%-d/%-m/%Y %I:%M%p UTC", tp);
    draw_meta_entry(cr, "created at", buf, &y_off, W, ch_w);
    if (meta->fieldmask & META_HAS_CREATED_TZ)
      snprintf(buf, 128, "original zone %c%02ld:%02ld",
               meta->created_at_tz < 0 ? '-' : '+',
               labs(meta->created_at_tz) / 3600,
               (labs(meta->created_at_tz) % 3600) / 60);
    draw_text(cr, 2 * META_INSET, y_off - 10, W - 4 * META_INSET, 19, MUTED,
              (meta->fieldmask & META_HAS_CREATED_TZ)
                  ? buf
                  : "assumed GMT, may be inaccurate",
              14, PANGO_WEIGHT_NORMAL, 0.0, 0.5);
    y_off += 25;
  }
  if (meta->fieldmask & META_HAS_MODIFIED) {
    struct tm *tp = gmtime(&meta->modified_at);
    strftime(buf, 128, "%-d/%-m/%Y %I:%M%p UTC", tp);
    draw_meta_entry(cr, "modified at", buf, &y_off, W, ch_w);
    if (meta->fieldmask & META_HAS_MODIFIED_TZ)
      snprintf(buf, 128, "original zone %c%02ld:%02ld",
               meta->modified_at_tz < 0 ? '-' : '+',
               labs(meta->modified_at_tz) / 3600,
               (labs(meta->modified_at_tz) % 3600) / 60);
    draw_text(cr, 2 * META_INSET, y_off - 10, W - 4 * META_INSET, 19, MUTED,
              (meta->fieldmask & META_HAS_MODIFIED_TZ)
                  ? buf
                  : "assumed GMT, may be inaccurate",
              14, PANGO_WEIGHT_NORMAL, 0.0, 0.5);
    y_off += 25;
  }
  if ((meta->fieldmask & (META_HAS_LAT | META_HAS_LON)) ==
      (META_HAS_LAT | META_HAS_LON)) {
    snprintf(buf, 128, "%lf, %lf", meta->lat, meta->lon);
    draw_meta_entry(cr, "gps", buf, &y_off, W, ch_w);
  }

  // currently unweidly - needs a nicer ui given typical size :// (or filtering)
  if (0 && meta->comments.size()) {
    draw_text(cr, 0, y_off, W - META_INSET, 20, MUTED, "tEXt/iTXt", 16,
              PANGO_WEIGHT_BOLD, 0.0, 0.5);
    y_off += 20;
    for (std::pair<std::string, std::string> comment : meta->comments) {
      std::string line = comment.second.length()
                             ? comment.first + ": " + comment.second
                             : comment.first;
      const size_t line_length = std::max(1, (W - 2 * META_INSET) / ch_w);
      for (size_t i = 0; i < line.size(); i += line_length) {
        draw_text(cr, META_INSET, y_off, W - 2 * META_INSET, 19, BLACK,
                  line.substr(i, line_length).c_str(), 14, PANGO_WEIGHT_NORMAL,
                  0.0, 0.5);
        y_off += 19;
      }
      y_off += 5;
    }
  }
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
    const char *id = get_attr_str_indexed("VIEWER_ID", idx);
    draw_text(cr, 12, 0, W - 24, H, WHITE, id ? id : "OBJ ", 14,
              PANGO_WEIGHT_BOLD, 0.0, 0.5);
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

} // namespace

GtkWidget *build_viewer_screen() {
  if (const char *path = get_attr_str("VIEWER_TMPDOC_PATH")) {
    std::remove(path);
    std::remove((std::string(path) + ".part").c_str());
  }
  GtkWidget *fixed = gtk_fixed_new();
  auto put = [fixed](GtkWidget *child, int x, int y) {
    gtk_fixed_put(GTK_FIXED(fixed), child, x, y);
  };

  put(make_backdrop(), 0, 0);
  put(make_text_button("exit", 40, 25, 16, BLACK, nav_press,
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

  GtkWidget *info = detail::new_area(280, 890);
  g_signal_connect(info, "expose-event", G_CALLBACK(draw_info), nullptr);
  put(info, 30, 60);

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

  return fixed;
}

} // namespace ui
