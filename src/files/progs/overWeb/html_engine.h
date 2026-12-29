#ifndef OVERWEB_HTML_ENGINE_H
#define OVERWEB_HTML_ENGINE_H

#include "libui/ui.h"

// Сброс и освобождение DOM-дерева, CSS и Layout-узлов
void html_reset(void);

// Парсинг HTML -> DOM -> CSS -> Layout под ширину viewport_w
void html_parse(const char* html, const char* base_url, int viewport_w);

// Пересчёт только Layout при изменении ширины окна (без перепарсинга HTML)
void html_relayout(int viewport_w);

// Вывод страницы ошибки
void html_set_error(const char* title, const char* msg, const char* tip);

// Текущий <title> страницы
const char* html_get_title(void);

// URL ссылки под курсором (или NULL)
const char* html_get_hover_url(void);

// Отрисовка, скролл, клики и формы. Возвращает URL перехода или NULL.
const char* html_render(ui_win_t* win, int vp_top, int vp_bot, int ww,
                        int mx, int my, int clicked, int wheel);

extern int legacy_mode;
void browser_reset(void);
void browser_parse(const char*,const char*,int);
void browser_relayout(int);
const char *browser_title(void);
const char *browser_hover(void);
const char *browser_render(ui_win_t*,int,int,int,int,int,int,int);
#endif
