#include <litehtml.h>
#include <litehtml/url.h>
extern "C" {
#include "net_tls.h"
}
using namespace litehtml;
void js_start(const char *);
void js_reset();
bool js_event(const element *, const char *);
bool js_frame(string &);
extern "C" {
int web_ui_textbox(void *, int, int, int, char *, int);
int web_ui_button(void *, int, int, int, int, const char *);
void web_ui_fill(void *, int, int, int, int, unsigned);
void web_ui_text(void *, int, int, const char *, unsigned);
int web_ui_text_width(const char *);
int web_img_load(const char *, int *, int *);
void web_img_draw(void *, int, int, int, int, int, int, int);
void html_reset();
void html_parse(const char *, const char *, int);
void html_relayout(int);
const char *html_get_title();
const char *html_get_hover_url();
const char *html_render(void *, int, int, int, int, int, int, int);
}
static unsigned rgb(web_color c) {
  return 0xff000000u | (c.red << 16) | (c.green << 8) | c.blue;
}
struct Page : document_container {
  void *win = nullptr;
  int width = 800, height = 500, scroll = 0, styles = 0;
  string base, title, hover, clicked;
  position clip;
  std::vector<position> clips;
  struct Image {
    int id = -1, w = 0, h = 0;
  };
  std::map<string, Image> images;
  string absolute(const string &path, const string &origin = "") {
    if (path.empty() || path.size() > 2048)
      return {};
    auto result = resolve(url(origin.empty() ? base : origin), url(path)).str();
    if (result.size() >= 512 || result.find_first_of("\r\n") != string::npos)
      return {};
    return result.find("https://") == 0 || result.find("http://") == 0
               ? result
               : string();
  }
  uint_ptr create_font(const char *, int, int weight, font_style,
                       unsigned decoration, font_metrics *f) override {
    f->height = 16;
    f->ascent = 13;
    f->descent = 3;
    f->x_height = 8;
    return 1 + (weight >= 600 ? 2 : 0) + (decoration & 1 ? 4 : 0);
  }
  void delete_font(uint_ptr) override {}
  int text_width(const char *t, uint_ptr) override {
    return web_ui_text_width(t);
  }
  void fill(int x, int y, int w, int h, web_color c) {
    int l = std::max(x, clip.x), t = std::max(y, clip.y);
    long r = std::min<long>((long)x + w, clip.right()),
         b = std::min<long>((long)y + h, clip.bottom());
    if (c.alpha && r > l && b > t)
      web_ui_fill(win, l, t, r - l, b - t, rgb(c));
  }
  void draw_text(uint_ptr, const char *t, uint_ptr font, web_color c,
                 const position &p) override {
    if (!c.alpha || p.y < clip.y || p.y + 16 > clip.bottom() ||
        p.x >= clip.right() || p.right() <= clip.x)
      return;
    web_ui_text(win, p.x, p.y, t, rgb(c));
    if (font & 2)
      web_ui_text(win, p.x + 1, p.y, t, rgb(c));
    if (font & 4)
      fill(p.x, p.y + 15, p.width, 1, c);
  }
  int pt_to_px(int n) const override { return n * 4 / 3; }
  int get_default_font_size() const override { return 16; }
  const char *get_default_font_name() const override { return "sans-serif"; }
  void draw_list_marker(uint_ptr, const list_marker &m) override {
    fill(m.pos.x, m.pos.y, 5, 5, m.color);
  }
  Image image(const char *s, const char *b) {
    auto key = absolute(s ? s : "", b ? b : "");
    if (key.empty())
      return {};
    auto it = images.find(key);
    if (it != images.end())
      return it->second;
    if (images.size() >= 32)
      return {};
    auto &i = images[key];
    i.id = web_img_load(key.c_str(), &i.w, &i.h);
    return i;
  }
  void load_image(const char *s, const char *b, bool) override { image(s, b); }
  void get_image_size(const char *s, const char *b, size &z) override {
    auto i = image(s, b);
    z.width = i.w;
    z.height = i.h;
  }
  void draw_background(uint_ptr,
                       const std::vector<background_paint> &layers) override {
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
      auto &p = it->clip_box;
      fill(p.x, p.y, p.width, p.height, it->color);
      if (it->image.empty())
        continue;
      auto i = image(it->image.c_str(), it->baseurl.c_str());
      if (i.id >= 0 && it->image_size.width <= 8192 &&
          it->image_size.height <= 8192)
        web_img_draw(win, i.id, it->position_x, it->position_y,
                     it->image_size.width, it->image_size.height, clip.y,
                     clip.bottom());
    }
  }
  void draw_borders(uint_ptr, const borders &b, const position &p,
                    bool) override {
    fill(p.x, p.y, p.width, b.top.width, b.top.color);
    fill(p.x, p.bottom() - b.bottom.width, p.width, b.bottom.width,
         b.bottom.color);
    fill(p.x, p.y, b.left.width, p.height, b.left.color);
    fill(p.right() - b.right.width, p.y, b.right.width, p.height,
         b.right.color);
  }
  void set_caption(const char *t) override { title = t ? t : ""; }
  void set_base_url(const char *u) override {
    auto a = absolute(u ? u : "");
    if (!a.empty())
      base = a;
  }
  void link(const document::ptr &, const element::ptr &) override {}
  void on_anchor_click(const char *u, const element::ptr &) override {
    clicked = absolute(u ? u : "");
  }
  void set_cursor(const char *) override {}
  void transform_text(string &t, text_transform tt) override {
    for (char &c : t) {
      if (tt == text_transform_uppercase && c >= 'a' && c <= 'z')
        c -= 32;
      else if (tt == text_transform_lowercase && c >= 'A' && c <= 'Z')
        c += 32;
    }
  }
  void import_css(string &text, const string &path, string &origin) override {
    static char buf[262144];
    auto u = absolute(path, origin);
    if (u.empty() || styles >= 6)
      return;
    ++styles;
    http_resp_t r{};
    if (!http_fetch(u.c_str(), buf, sizeof buf, &r, nullptr) &&
        r.status_code == 200 && r.body_len > 0 &&
        r.body_len < (int)sizeof buf) {
      text.assign(buf, r.body_len);
      origin = r.final_url;
    }
  }
  void set_clip(const position &p, const border_radiuses &) override {
    clips.push_back(clip);
    int x = std::max(clip.x, p.x), y = std::max(clip.y, p.y);
    clip = position(x, y, std::max(0, std::min(clip.right(), p.right()) - x),
                    std::max(0, std::min(clip.bottom(), p.bottom()) - y));
  }
  void del_clip() override {
    if (!clips.empty()) {
      clip = clips.back();
      clips.pop_back();
    }
  }
  void get_client_rect(position &p) const override {
    p = position(0, 0, width, height);
  }
  element::ptr create_element(const char *, const string_map &,
                              const document::ptr &) override {
    return nullptr;
  }
  void get_media_features(media_features &m) const override {
    m.type = media_type_screen;
    m.width = m.device_width = width;
    m.height = m.device_height = height;
    m.color = 8;
    m.resolution = 96;
  }
  void get_language(string &l, string &c) const override {
    l = "ru";
    c = "RU";
  }
};
static Page page;
static document::ptr doc;
#include "forms.inc"
extern "C" {
int legacy_mode;
void browser_reset() {
  js_reset();
  controls.clear();
  doc.reset();
  page = Page();
  html_reset();
}
void browser_relayout(int w) {
  if (!doc)
    return html_relayout(w);
  page.width = std::max(1, w - 9);
  doc->media_changed();
  doc->render(page.width);
}
void browser_parse(const char *s, const char *u, int w) {
  browser_reset();
  if (legacy_mode)
    return html_parse(s, u, w);
  page.base = u;
  js_start(u);
  page.width = std::max(1, w - 9);
  doc = document::createFromString(
      s, &page, master_css,
      "input,textarea,button {min-width:120px; min-height:26px} "
      "input[name=q],textarea[name=q]{min-width:300px} "
      "input[type=submit]{width:144px;height:26px}");
  if (!doc || !doc->root()) {
    doc.reset();
    html_parse(s, u, w);
    return;
  }
  doc->render(page.width);
  find_controls(doc->root());
}
const char *browser_title() {
  return doc ? page.title.c_str() : html_get_title();
}
const char *browser_hover() {
  return doc ? (page.hover.empty() ? nullptr : page.hover.c_str())
             : html_get_hover_url();
}
const char *browser_render(void *win, int top, int bot, int w, int x, int y,
                           int click, int wheel) {
  if (!doc)
    return html_render(win, top, bot, w, x, y, click, wheel);
  int h = bot - top;
  if (h < 1)
    return nullptr;
  if (page.height != h) {
    page.height = h;
    browser_relayout(w);
  }
  int limit = std::max(0, doc->height() - h);
  page.scroll = std::clamp(page.scroll + wheel * 48, 0, limit);
  page.win = win;
  page.clip = position(0, top, w, h);
  web_ui_fill(win, 0, top, w, h, 0xffffffff);
  page.clicked.clear();
  if (js_frame(page.clicked)) {
    if (auto title = doc->root()->select_one("title")) {
      page.title.clear();
      title->get_text(page.title);
    }
    doc->rebuild_after_script();
    doc->render(page.width);
    controls.clear();
    find_controls(doc->root());
  }
  page.hover.clear();
  position::vector boxes;
  if (y >= top && y < bot && x >= 0 && x < page.width) {
    int dy = y - top + page.scroll;
    doc->on_mouse_over(x, dy, x, y - top, boxes);
    for (auto e = doc->get_over_element(); e; e = e->parent()) {
      auto href = e->get_attr("href");
      if (href) {
        page.hover = page.absolute(href);
        break;
      }
    }
    auto target = doc->get_over_element();
    while (target && !*target->get_tagName())
      target = target->parent();
    if (click && js_event(target.get(), "click")) {
      doc->on_lbutton_down(x, dy, x, y - top, boxes);
      doc->on_lbutton_up(x, dy, x, y - top, boxes);
    }
  } else
    doc->on_mouse_leave(boxes);
  position viewport = page.clip;
  doc->draw(0, 0, top - page.scroll, &viewport);
  draw_controls(top, bot, w);
  if (limit) {
    int bar = std::min(h, std::max(12, int((long)h * h / doc->height())));
    web_ui_fill(win, w - 7, top + long(page.scroll) * (h - bar) / limit, 5, bar,
                0xff8595a3);
  }
  return page.clicked.empty() ? nullptr : page.clicked.c_str();
}
}
