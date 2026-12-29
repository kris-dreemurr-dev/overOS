// Linux x86-64 smoke test for the freestanding engine. Only the window,
// heap backing store and network are replaced. No host C++ runtime.
#include "net_tls.h"
#include <string.h>
static void finish(int code) {
  asm volatile("syscall" ::"a"(60), "D"(code) : "rcx", "r11", "memory");
  __builtin_unreachable();
}
void web_abort(void) { finish(90); }
static char heap[16 << 20];
static size_t used = 8;
void *web_malloc(size_t n) {
  if (n > sizeof heap - used)
    finish(91);
  used += n;
  return heap + used - n;
}
void web_free(void *p) {}
extern long strtol(const char *, char **, int);
long __isoc23_strtol(const char *s, char **e, int b) { return strtol(s, e, b); }
int http_fetch(const char *u, char *b, int cap, http_resp_t *r,
               void (*cb)(const char *)) {
  if (!strcmp(u, "https://example.org/docs/test.js"))
    strcpy(b, "document.getElementById('a').textContent=String(Math.sqrt(81));"
              "document.title=document.querySelector('#a').textContent;");
  else if (!strcmp(u, "https://example.org/style.css"))
    strcpy(b, "a {color:#123456}");
  else
    finish(10);
  strcpy(r->final_url, u);
  r->status_code = 200;
  r->body_len = strlen(b);
  return 0;
}
static int x, y, seen;
void web_ui_text(void *w, int l, int t, const char *s, unsigned c) {
  if (!strcmp(s, "Next") && c == 0xff123456) {
    x = l + 2;
    y = t + 6;
    seen++;
  }
}
int web_ui_text_width(const char *s) { return strlen(s) * 8; }
void web_ui_fill(void *w, int l, int t, int width, int h, unsigned c) {
  if (t < 74 || t + h > 600)
    finish(11);
}
int web_img_load(const char *s, int *w, int *h) { return -1; }
void web_img_draw(void *w, int i, int l, int t, int a, int b, int c, int d) {}
void html_reset(void) {}
void html_parse(const char *s, const char *u, int w) { finish(12); }
void html_relayout(int w) { finish(13); }
const char *html_get_title(void) { return 0; }
const char *html_get_hover_url(void) { return 0; }
const char *html_render(void *w, int a, int b, int c, int d, int e, int f,
                        int g) {
  finish(14);
  return 0;
}
void web_init(void);
static uint64_t ticks;
static int enter;
uint64_t web_ticks(void) { return ticks; }
double web_epoch(void) { return 0; }
int js_ok(void);
int js_errors(void);
void browser_parse(const char *, const char *, int);
void browser_reset(void);
void browser_relayout(int);
const char *browser_title(void);
const char *browser_render(void *, int, int, int, int, int, int, int);
__attribute__((force_align_arg_pointer)) void _start(void) {
  web_init();
  for (int i = 0; i < 5; i++) {
    browser_parse(
        "<title>Old</title><script>var "
        "a=21;document.title='Test';document.querySelector('a').textContent=(a*"
        "2===42)?'Next':'Error';</script><link rel=stylesheet "
        "href='/style.css'><div "
        "style='display:flex'><a href='next'>Old</a><p>Привет</p></div>",
        "https://example.org/docs/index", 800);
    if (js_ok() != 1 || js_errors())
      finish(4);
    if (strcmp(browser_title(), "Test"))
      finish(1);
    browser_relayout(480);
    seen = 0;
    browser_render(0, 74, 600, 480, 0, 0, 0, 0);
    if (!seen)
      finish(2);
    const char *url = browser_render(0, 74, 600, 480, x, y, 1, 0);
    if (!url || strcmp(url, "https://example.org/docs/next"))
      finish(3);
    browser_reset();
  }
  browser_parse("<script>while(true){}</script>", "https://example.org/", 800);
  if (!js_errors())
    finish(5);
  browser_parse("<title>Old</title><p id=a>0</p><script src='test.js'></script>"
                "<script src='https://other.invalid/b.js'></script>"
                "<script type='application/json'>{}</script>",
                "https://example.org/docs/index", 800);
  if (js_ok() != 1 || js_errors() || strcmp(browser_title(), "9"))
    finish(6);
  browser_parse("<title>Old</title><script>throw Error('test')</script>"
                "<script>document.title='Recovered'</script>",
                "https://example.org/", 800);
  if (js_ok() != 1 || js_errors() != 1 || strcmp(browser_title(), "Recovered"))
    finish(7);
  browser_parse("<title>Old</title><form action='/search'><input type=hidden "
                "name=hl value=ru>"
                "<input type=search name=q></form><script>"
                "var "
                "t=document.createElement('span');t.classList.add('result');"
                "document.body.appendChild(t);"
                "if(document.querySelectorAll('span.result').length!==1)throw "
                "Error('query');"
                "document.documentElement.addEventListener('input',function(e){"
                "document.title=e.target.value});"
                "var z=setTimeout(function(){throw "
                "Error('uncancelled');},1);clearTimeout(z);"
                "setTimeout(function(){t.textContent='late';document.title=t."
                "textContent;},5);"
                "</script>",
                "https://example.org/", 800);
  if (js_errors() || js_ok() != 1)
    finish(8);
  ticks = 10;
  browser_render(0, 74, 600, 800, 0, 0, 0, 0);
  if (strcmp(browser_title(), "late") || js_errors())
    finish(9);
  enter = 1;
  const char *query = browser_render(0, 74, 600, 800, 0, 0, 0, 0);
  if (!query ||
      strcmp(query, "https://example.org/search?hl=ru&q=C%2B%2B+linux"))
    finish(15);
  enter = 0;
  browser_render(0, 74, 600, 800, 0, 0, 0, 0);
  if (strcmp(browser_title(), "C++ linux"))
    finish(16);
  browser_parse("<form><input "
                "name=q></"
                "form><script>document.addEventListener('submit',function(e){e."
                "preventDefault()});</script>",
                "https://example.org/", 800);
  enter = 1;
  if (browser_render(0, 74, 600, 800, 0, 0, 0, 0) || js_errors())
    finish(17);
  browser_reset();
  finish(0);
}
int web_ui_textbox(void *w, int x, int y, int width, char *value, int cap) {
  if (enter)
    strcpy(value, "C++ linux");
  return enter;
}
int web_ui_button(void *w, int x, int y, int width, int h, const char *label) {
  return 0;
}
