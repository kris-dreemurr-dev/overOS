#ifndef OVERWEB_CSS_ENGINE_H
#define OVERWEB_CSS_ENGINE_H

#include <stdint.h>
#include <stddef.h>

#define DISP_INLINE       0
#define DISP_BLOCK        1
#define DISP_NONE         2
#define DISP_FLEX         3
#define DISP_INLINE_BLOCK 4

#define ALIGN_LEFT   0
#define ALIGN_CENTER 1
#define ALIGN_RIGHT  2

#define FLEX_ROW 0
#define FLEX_COL 1

#define JUSTIFY_START   0
#define JUSTIFY_CENTER  1
#define JUSTIFY_END     2
#define JUSTIFY_BETWEEN 3

#define FLOAT_NONE  0
#define FLOAT_LEFT  1
#define FLOAT_RIGHT 2

#define POS_STATIC 0
#define POS_FIXED  1

typedef struct {
    uint8_t  display;
    uint8_t  align;
    uint8_t  bold;
    uint8_t  no_underline;
    uint8_t  is_code;
    uint8_t  is_pre;
    uint8_t  heading;
    uint8_t  is_link;
    uint8_t  left_bar;
    uint8_t  margin_auto;
    uint8_t  flex_dir;
    uint8_t  justify;
    uint8_t  float_mode;
    uint8_t  position;
    uint8_t  has_bottom;
    int16_t  bottom_val;
    int16_t  border_radius;
    int16_t  gap;
    int16_t  width;      // 0 = auto
    int16_t  max_width;  // 0 = none
    uint32_t color;
    uint32_t bg_color;
    uint32_t border_color;
    int16_t  margin_top, margin_bot, margin_left, margin_right;
    int16_t  pad_top, pad_bot, pad_left, pad_right;
    const char* link_href;
} computed_style_t;

typedef struct dom_node {
    uint8_t          is_text;
    char             tag[20];
    char*            text;
    char*            id;
    char*            cls;
    char*            href;
    char*            src;
    char*            alt;
    char*            style_attr;
    char*            input_type;
    char*            input_name;
    char*            form_action;
    uint8_t          checked;
    int16_t          img_id;
    int16_t          img_w, img_h;
    char*            input_buf;

    computed_style_t style;

    struct dom_node* parent;
    struct dom_node* first_child;
    struct dom_node* last_child;
    struct dom_node* next_sibling;
} dom_node_t;

void     css_reset(void);
void     css_parse_stylesheet(const char* css, int len);
void     css_compute_tree(dom_node_t* root);
uint32_t css_ensure_contrast(uint32_t fg, uint32_t bg);
uint32_t css_get_body_bg(void);

#endif
