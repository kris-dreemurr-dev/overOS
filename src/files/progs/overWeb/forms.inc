// Controls are attached to a document, and use the boxes computed by litehtml.
struct Control {
  element::ptr node, form;
  string type, name;
  char value[384] = {};
};
static std::vector<Control> controls;
static void find_controls(const element::ptr &e, element::ptr form = {}) {
  if (controls.size() >= 256)
    return;
  string tag = e->get_tagName();
  if (tag == "form")
    form = e;
  if (form && (tag == "input" || tag == "textarea" || tag == "button")) {
    Control field;
    field.node = e;
    field.form = form;
    field.type = e->get_attr("type", tag == "button" ? "submit" : "text");
    field.name = e->get_attr("name", "");
    string v = e->get_attr("value", "");
    if (tag == "textarea" || tag == "button")
      e->get_text(v);
    if (v.size() < sizeof field.value)
      memcpy(field.value, v.c_str(), v.size() + 1);
    controls.push_back(field);
  }
  for (auto &child : e->children())
    find_controls(child, form);
}
static string encode_field(const string &s) {
  const char hex[] = "0123456789ABCDEF";
  string result;
  for (unsigned char c : s) {
    if (c == ' ')
      result += '+';
    else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
             (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
             c == '*')
      result += c;
    else {
      result += '%';
      result += hex[c >> 4];
      result += hex[c & 15];
    }
  }
  return result;
}
static bool editable(const Control &f) {
  return f.type == "text" || f.type == "search" || f.type == "url" ||
         f.type == "email";
}
static void submit_form(Control &source) {
  auto form = source.form;
  if (!js_event(form.get(), "submit"))
    return;
  if (strcasecmp(form->get_attr("method", "get"), "get"))
    return;
  string action = form->get_attr("action", "");
  auto target = page.absolute(action.empty() ? page.base : action);
  if (target.empty())
    return;
  target = target.substr(0, target.find_first_of("?#"));
  char sep = '?';
  for (auto &f : controls) {
    if (f.form != form || f.name.empty() || f.node->get_attr("disabled"))
      continue;
    if (!editable(f) && f.type != "hidden" &&
        (&f != &source || f.type != "submit"))
      continue;
    target += sep;
    sep = '&';
    target += encode_field(f.name) + "=" +
              encode_field(f.node->get_attr("value", f.value));
    if (target.size() >= 512)
      return;
  }
  page.clicked = target;
}
static void draw_controls(int top, int bottom, int width) {
  int prevRight = 0, prevY = -100;
  for (auto &f : controls) {
    if (f.node->get_attr("disabled") || (!editable(f) && f.type != "submit"))
      continue;
    auto p = f.node->get_placement();
    int y = top + p.y - page.scroll;
    int w = std::min(p.width, width - p.x - 4);
    if (p.x < 0 || w < 20 || p.height < 1 || y < top || y + 26 > bottom)
      continue;
    if (f.type == "submit") {
      // Intrinsic button sizes are unknown to litehtml for native widgets.
      if (y > prevY - 20 && y < prevY + 20 && p.x < prevRight &&
          p.x + w > prevRight - w - 4)
        p.x = prevRight;
      w = std::min(w, width - p.x - 4);
      if (w < 20)
        continue;
      prevRight = p.x + w + 4;
      prevY = y;
    }
    if (editable(f)) {
      string before = f.value;
      bool enter = web_ui_textbox(page.win, p.x, y, w, f.value, sizeof f.value);
      if (before != f.value) {
        f.node->set_attr("value", f.value);
        js_event(f.node.get(), "input");
      }
      if (enter)
        submit_form(f);
    } else if (web_ui_button(page.win, p.x, y, w, 26,
                             *f.value ? f.value : "Submit"))
      submit_form(f);
  }
}
