// One Duktape heap per document. Run classic scripts after HTML parsing,
// before litehtml computes styles and constructs its rendering tree.
extern "C" {
#include "duktape/duktape.h"
}
#include <litehtml.h>
#include <litehtml/el_space.h>
#include <litehtml/el_text.h>
#include <litehtml/url.h>
extern "C" {
#include "net_tls.h"
uint64_t web_ticks();
double web_epoch();
}
using namespace litehtml;
namespace {
struct Budget {
  size_t bytes = 0;
  unsigned interrupts = 0, mutations = 0, queries = 0;
  uint64_t deadline = 0;
  bool stopped = false;
};
struct alignas(16) Header {
  size_t size;
};
void *allocate(void *ud, size_t n) {
  auto &b = *static_cast<Budget *>(ud);
  if (!n || n > 8 * 1024 * 1024 - b.bytes)
    return nullptr;
  auto h = static_cast<Header *>(malloc(n + sizeof(Header)));
  if (!h)
    return nullptr;
  h->size = n;
  b.bytes += n;
  return h + 1;
}
void release(void *ud, void *p) {
  if (!p)
    return;
  auto h = static_cast<Header *>(p) - 1;
  static_cast<Budget *>(ud)->bytes -= h->size;
  free(h);
}
void *resize(void *ud, void *p, size_t n) {
  if (!n) {
    release(ud, p);
    return nullptr;
  }
  auto q = allocate(ud, n);
  if (q && p) {
    memcpy(q, p, std::min(n, (static_cast<Header *>(p) - 1)->size));
    release(ud, p);
  }
  return q;
}
struct State {
  Budget budget;
  std::vector<element::ptr> nodes;
  std::vector<element::ptr> scripts;
  std::map<const element *, int> ids;
  std::vector<int> found;
  string result;
  void visit(const element::ptr &e) {
    auto name = e->get_tagName();
    if (name && *name) {
      if (!strcmp(name, "script")) {
        if (scripts.size() < 24)
          scripts.push_back(e);
      }
      ids[e.get()] = nodes.size();
      nodes.push_back(e);
    }
    for (auto &child : e->children())
      visit(child);
  }
};
State *active;
string base;
int good, bad;
static State pageState;
static duk_context *ctx;
static uint64_t wake = UINT64_MAX, started;
static string navigation;
static bool dirty;
static int indexOf(const element *e) {
  auto it = active->ids.find(e);
  return it == active->ids.end() ? -1 : it->second;
}
static void pushIds(duk_context *c) {
  duk_push_array(c);
  unsigned j = 0;
  for (int i : active->found) {
    duk_push_int(c, i);
    duk_put_prop_index(c, -2, j++);
  }
}
duk_ret_t find_node(duk_context *c) {
  const char *s = duk_require_string(c, 0);
  int root = duk_require_int(c, 1);
  bool all = duk_get_boolean(c, 2);
  if (++active->budget.queries > 1024 || strlen(s) > 192 || root < -1 ||
      root >= int(active->nodes.size()))
    return DUK_RET_RANGE_ERROR;
  active->found.clear();
  if (*s) {
    auto parent = active->nodes[root < 0 ? 0 : root];
    css_selector sel;
    if (sel.parse(s)) {
      for (auto &n : parent->select_all(sel)) {
        int id = indexOf(n.get());
        if (id < 0 || id == root)
          continue;
        active->found.push_back(id);
        if (!all || active->found.size() >= 1024)
          break;
      }
    }
  }
  pushIds(c);
  return 1;
}
duk_ret_t tree(duk_context *c) {
  const char *op = duk_require_string(c, 0);
  int id = duk_require_int(c, 1);
  if (++active->budget.queries > 1024)
    return DUK_RET_RANGE_ERROR;
  if (!strcmp(op, "create")) {
    const char *tag = duk_require_string(c, 2);
    if (!*tag || strlen(tag) > 48 || ++active->budget.mutations > 256)
      return DUK_RET_RANGE_ERROR;
    auto n = active->nodes.front()->get_document()->create_element(tag, {});
    if (!n)
      return DUK_RET_TYPE_ERROR;
    active->ids[n.get()] = active->nodes.size();
    active->nodes.push_back(n);
    duk_push_int(c, active->nodes.size() - 1);
    return 1;
  }
  if (id < 0 || id >= int(active->nodes.size()))
    return DUK_RET_RANGE_ERROR;
  auto e = active->nodes[id].get();
  if (!strcmp(op, "parent")) {
    int p = indexOf(e->parent().get());
    duk_push_int(c, p);
    return 1;
  }
  if (!strcmp(op, "children")) {
    active->found.clear();
    for (auto &n : e->children()) {
      int i = indexOf(n.get());
      if (i >= 0)
        active->found.push_back(i);
    }
    pushIds(c);
    return 1;
  }
  int child = duk_require_int(c, 2);
  if (child <= 0 || child >= int(active->nodes.size()) ||
      ++active->budget.mutations > 256)
    return DUK_RET_RANGE_ERROR;
  auto &n = active->nodes[child];
  if (!strcmp(op, "append")) {
    for (auto p = active->nodes[id]; p; p = p->parent())
      if (p == n)
        return DUK_RET_TYPE_ERROR;
    if (auto p = n->parent())
      p->removeChild(n);
    if (!e->appendChild(n))
      return DUK_RET_TYPE_ERROR;
  } else if (strcmp(op, "remove") || !e->removeChild(n))
    return DUK_RET_TYPE_ERROR;
  dirty = true;
  return 0;
}
duk_ret_t now(duk_context *c) {
  duk_push_number(c, web_ticks() - started);
  return 1;
}
duk_ret_t schedule(duk_context *c) {
  auto due = duk_require_number(c, 0);
  wake = due >= 0 && due < 1e12 ? started + uint64_t(due) : UINT64_MAX;
  return 0;
}
bool same_origin(const string &);
duk_ret_t navigate(duk_context *c) {
  auto path = duk_require_string(c, 0);
  if (!*path || strlen(path) >= 512)
    return DUK_RET_RANGE_ERROR;
  auto u = resolve(url(base), url(path)).str();
  if (same_origin(u) && u != base)
    navigation = u;
  return 0;
}
duk_ret_t access_node(duk_context *c) {
  auto i = duk_require_uint(c, 0);
  auto key = duk_require_string(c, 1);
  if (i >= active->nodes.size())
    return DUK_RET_RANGE_ERROR;
  auto e = active->nodes[i].get();
  bool text = !strcmp(key, "textContent");
  if (duk_get_top(c) == 2) {
    if (++active->budget.queries > 1024)
      return DUK_RET_RANGE_ERROR;
    auto &out = active->result;
    out.clear();
    if (text)
      e->get_text(out);
    else if (!strcmp(key, "@tag"))
      out = e->get_tagName();
    else if (auto v = e->get_attr(key))
      out = v;
    else {
      duk_push_null(c);
      return 1;
    }
    duk_push_string(c, out.c_str());
    return 1;
  }
  auto value = duk_require_string(c, 2);
  if (strlen(value) > 4096 || ++active->budget.mutations > 256)
    return DUK_RET_RANGE_ERROR;
  if (text) {
    dirty = true;
    auto doc = e->get_document();
    while (!e->children().empty()) {
      auto child = e->children().front();
      if (!e->removeChild(child))
        break;
    }
    doc->container()->split_text(
        value,
        [&](const char *t) {
          e->appendChild(std::make_shared<el_text>(t, doc));
        },
        [&](const char *t) {
          e->appendChild(std::make_shared<el_space>(t, doc));
        });
  } else if (!strcmp(key, "class") || !strcmp(key, "style") ||
             !strcmp(key, "title") || !strcmp(key, "id") ||
             !strcmp(key, "value") || !strcmp(key, "name") ||
             !strcmp(key, "type") || !strcmp(key, "href") ||
             !strcmp(key, "src")) {
    e->set_attr(key, value);
    dirty = true;
  }
  return 0;
}
const char bootstrap[] =
#include "webapi.inc"
    ;
bool evaluate(duk_context *c, const char *code, size_t n) {
  int result = duk_peval_lstring(c, code, n);
  duk_pop(c);
  return !result;
}
bool same_origin(const string &u) {
  auto pos = base.find("://");
  if (pos == string::npos)
    return false;
  string origin = base.substr(0, base.find('/', pos + 3));
  return (origin.find("https://") == 0 || origin.find("http://") == 0) &&
         u.find(origin + "/") == 0 && u.size() < 512 &&
         u.find_first_of("\r\n") == string::npos;
}
} // namespace
extern "C" double js_now() { return web_epoch(); }
extern "C" int js_timeout(void *ud) {
  auto &b = *static_cast<Budget *>(ud);
  if (++b.interrupts > 16 || web_ticks() > b.deadline)
    b.stopped = true;
  return b.stopped;
}
extern "C" int js_ok() { return good; }
extern "C" int js_errors() { return bad; }
void js_reset() {
  if (ctx)
    duk_destroy_heap(ctx);
  ctx = nullptr;
  active = nullptr;
  pageState = State{};
  navigation.clear();
  wake = UINT64_MAX;
  dirty = false;
}
void js_start(const char *u) {
  base = u;
  good = bad = 0;
}
namespace litehtml {
void overweb_scripts(const document::ptr &);
}
void litehtml::overweb_scripts(const document::ptr &doc) {
  auto &state = pageState;
  state.visit(doc->root());
  if (state.scripts.empty())
    return;
  active = &state;
  auto &b = state.budget;
  b.deadline = web_ticks() + 1500;
  auto c = duk_create_heap(allocate, resize, release, &b, nullptr);
  if (!c) {
    bad++;
    active = nullptr;
    return;
  }
  ctx = c;
  started = web_ticks();
  duk_push_string(c, base.c_str());
  duk_put_global_string(c, "_url");
  position view;
  doc->container()->get_client_rect(view);
  duk_push_int(c, view.width);
  duk_put_global_string(c, "_width");
  duk_push_int(c, view.height);
  duk_put_global_string(c, "_height");
  duk_push_c_function(c, tree, DUK_VARARGS);
  duk_put_global_string(c, "_tree");
  duk_push_c_function(c, now, 0);
  duk_put_global_string(c, "_now");
  duk_push_c_function(c, schedule, 1);
  duk_put_global_string(c, "_schedule");
  duk_push_c_function(c, navigate, 1);
  duk_put_global_string(c, "_nav");
  duk_push_c_function(c, find_node, 3);
  duk_put_global_string(c, "_find");
  duk_push_c_function(c, access_node, DUK_VARARGS);
  duk_put_global_string(c, "_access");
  unsigned external = 0;
  if (evaluate(c, bootstrap, sizeof bootstrap - 1)) {
    for (auto &e : state.scripts) {
      if (b.stopped)
        break;
      string type = e->get_attr("type", "");
      if (!type.empty() && type != "text/javascript" &&
          type != "application/javascript")
        continue;
      string code;
      if (auto src = e->get_attr("src")) {
        if (external >= 3 || strlen(src) > 512)
          continue;
        auto u = resolve(url(base), url(src)).str();
        if (!same_origin(u))
          continue;
        ++external;
        static char buf[131072];
        http_resp_t r{};
        auto before = web_ticks();
        int rc = http_fetch(u.c_str(), buf, sizeof buf, &r, nullptr);
        b.deadline += web_ticks() - before;
        if (rc || r.status_code != 200 || !same_origin(r.final_url) ||
            r.body_len <= 0 || r.body_len >= int(sizeof buf) - 1) {
          bad++;
          continue;
        }
        code.assign(buf, r.body_len);
      } else
        e->get_text(code);
      if (code.empty())
        continue;
      if (code.size() <= 131072 && evaluate(c, code.c_str(), code.size()))
        good++;
      else
        bad++;
    }
    const char ready[] = "document._ready();";
    if (!b.stopped && !evaluate(c, ready, sizeof ready - 1))
      bad++;
  } else
    bad++;
  dirty = false;
}
static bool invoke(const char *code) {
  if (!ctx || active->budget.stopped)
    return true;
  auto &b = active->budget;
  b.interrupts = 0;
  b.deadline = web_ticks() + 200;
  int rc = duk_peval_string(ctx, code);
  bool result = rc || !duk_is_boolean(ctx, -1) || duk_get_boolean(ctx, -1);
  if (rc)
    bad++;
  duk_pop(ctx);
  return result;
}
bool js_event(const element *e, const char *k) {
  if (!ctx)
    return true;
  int i = indexOf(e);
  if (i < 0)
    return true;
  char call[96];
  snprintf(call, sizeof call, "_event(%d,'%s')", i, k);
  return invoke(call);
}
bool js_frame(string &target) {
  if (ctx && web_ticks() >= wake) {
    wake = UINT64_MAX;
    invoke("_tick()");
  }
  if (!navigation.empty()) {
    target = navigation;
    navigation.clear();
  }
  bool changed = dirty;
  dirty = false;
  return changed;
}
