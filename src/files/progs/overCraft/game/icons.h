#ifndef OVCRAFT_ICONS_H
#define OVCRAFT_ICONS_H
// =============================================================================
// icons.h — значки в слотах инвентаря и панели.
//
// Блок — кубик под углом, как в Minecraft (ортографическая проекция с
// поворотом на 45° и наклоном на 30°): верх и две стороны с текстурами
// блока, стороны темнее. Предмет — его плоская картинка. Значок строится
// один раз на каждый размер и кешируется; рисуется прямо в кадр окна.
// =============================================================================

#include <stdint.h>
#include "engine/ovengine_ll.h"
#include "libui/ui.h"
#include "game/model.h"

namespace icons {

void init(ov::Renderer* r);
// size — сторона значка в пикселях
void draw(ui_win_t* w, int x, int y, int size, uint16_t id);
// Предмет в слоте: значок, число (если больше одного) и полоска износа
// инструмента (wear — сколько прочности потрачено), как в Minecraft
void slot(ui_win_t* w, int x, int y, int size, uint16_t id, int count, int wear = 0);

// Предпросмотр моделей прямо в окне (Стив в инвентаре, как в Minecraft):
// begin — прямоугольник окна и точка «ступни посередине» в нём; model —
// модель в позе: base переводит пиксели модели в пиксели экрана (масштаб и
// поворот), x вправо, y вверх от ступней, z — дальше от смотрящего; свой
// z-буфер, вырезы по альфе развёртки
void preview_begin(ui_win_t* w, int x, int y, int ww, int hh, int foot_x, int foot_y);
void preview_model(const Model& m, const Model::Pose& pose, const ov::Mat4& base);

} // namespace icons

#endif
