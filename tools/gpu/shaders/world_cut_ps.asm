// Пиксельный шейдер мира overCraft, SIMD16, Haswell (вырезы: проверка альфы).
// Атрибуты вершины (r3d_wvert_t):
//   0 = (u/w, v/w, 1/w, яркость)     плоскости g6.0 g6.4 g7.0 g7.4
//   1 = (слой, туман/w, zk, zb)       g8.0 g8.4 g9.0 g9.4
//   2 = (небо R, G, B, 0)             g10.0 g10.4 g11.0
// Барицентрика g2..g5 (с перспективой; у вершин w = 1, она линейна).
// u, v = (u/w)/(1/w), (v/w)/(1/w) — перспектива как у программного движка;
// тексель из массива текстур (поверхность 2, слой — третья координата),
// умножить на яркость, затем туман: c + (небо - c) * туман. Туман тоже с
// перспективой: вершина несёт туман*1/w, здесь — делим на 1/w и зажимаем.
// Альфа — альфа текселя: по ней работают вырезы и полупрозрачность.
//
// Два выхода: render target 0 — кадр, render target 1 — глубина для
// процессора (zk * 1/w + zb: мир 1/w, рука 1e30, небо 0).
// На Haswell при нескольких выходах каждое сообщение записи обязано нести
// заголовок (копия g0..g1: маска пикселей потока), а в заголовке второго —
// номер выхода (слово 2, по нему выбирается запись BLEND_STATE). Так делает
// Mesa (lower_fb_write: «ver < 11 && nr_color_regions > 1» — всегда с
// заголовком). Без заголовка вырезы (проверка альфы) вешали 3D-движок.
// Вырезы: проверка альфы смотрит на альфу выхода 0, поэтому второму выходу
// она передаётся явно — бит 11 слова 0 заголовка («Source0 Alpha Present to
// RenderTarget») и два регистра альфы сразу после заголовка (Mesa:
// alpha_test_replicate_alpha).
// Binding table: 0 — кадр, 1 — глубина, 2 — массив текстур.
// Сборка: build/mesa/bin/elk_asm -g hsw -t c_literal world_cut_ps.asm
pln(16)         g20<1>F         g6<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g22<1>F         g6.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln(16)         g24<1>F         g7<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g26<1>F         g7.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln(16)         g30<1>F         g8<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g32<1>F         g8.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln(16)         g34<1>F         g10<0,1,0>F     g2<8,8,1>F      { align1 1H };
pln(16)         g36<1>F         g10.4<0,1,0>F   g2<8,8,1>F      { align1 1H };
pln(16)         g38<1>F         g11<0,1,0>F     g2<8,8,1>F      { align1 1H };
pln(16)         g52<1>F         g9<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g54<1>F         g9.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
math inv(16)    g28<1>F         g24<8,8,1>F     null<8,8,1>F    { align1 1H };
mul.sat(16)     g32<1>F         g32<8,8,1>F     g28<8,8,1>F     { align1 1H };
mul(16)         g60<1>F         g20<8,8,1>F     g28<8,8,1>F     { align1 1H };
mul(16)         g62<1>F         g22<8,8,1>F     g28<8,8,1>F     { align1 1H };
mov(16)         g64<1>F         g30<8,8,1>F                     { align1 1H };
send(16)        g12<1>UW        g60<8,8,1>F     0x0c840002
                            sampler MsgDesc: sample SIMD16 Surface = 2 Sampler = 0 mlen 6 rlen 8 { align1 1H };
mul(16)         g40<1>F         g12<8,8,1>F     g26<8,8,1>F     { align1 1H };
mul(16)         g42<1>F         g14<8,8,1>F     g26<8,8,1>F     { align1 1H };
mul(16)         g44<1>F         g16<8,8,1>F     g26<8,8,1>F     { align1 1H };
add(16)         g46<1>F         g34<8,8,1>F     -g40<8,8,1>F    { align1 1H };
add(16)         g48<1>F         g36<8,8,1>F     -g42<8,8,1>F    { align1 1H };
add(16)         g50<1>F         g38<8,8,1>F     -g44<8,8,1>F    { align1 1H };
mul(16)         g46<1>F         g46<8,8,1>F     g32<8,8,1>F     { align1 1H };
mul(16)         g48<1>F         g48<8,8,1>F     g32<8,8,1>F     { align1 1H };
mul(16)         g50<1>F         g50<8,8,1>F     g32<8,8,1>F     { align1 1H };
mov(16)         g100<1>UD       g0<8,8,1>UD                     { align1 WE_all 1H };
add(16)         g102<1>F        g40<8,8,1>F     g46<8,8,1>F     { align1 1H };
add(16)         g104<1>F        g42<8,8,1>F     g48<8,8,1>F     { align1 1H };
add(16)         g106<1>F        g44<8,8,1>F     g50<8,8,1>F     { align1 1H };
mov(16)         g108<1>F        g18<8,8,1>F                     { align1 1H };
sendc(16)       null<1>UW       g100<8,8,1>F    0x140b0000
                            render MsgDesc: RT write SIMD16 Surface = 0 mlen 10 rlen 0 { align1 1H };
mov(16)         g116<1>UD       g0<8,8,1>UD                     { align1 WE_all 1H };
mov(1)          g116.2<1>UD     0x00000001UD                    { align1 WE_all 1N };
or(1)           g116<1>UD       g116<0,1,0>UD   0x00000800UD    { align1 WE_all 1N };
mov(16)         g118<1>F        g18<8,8,1>F                     { align1 1H };
mul(16)         g56<1>F         g24<8,8,1>F     g52<8,8,1>F     { align1 1H };
add(16)         g120<1>F        g56<8,8,1>F     g54<8,8,1>F     { align1 1H };
mov(16)         g122<1>F        g120<8,8,1>F                    { align1 1H };
mov(16)         g124<1>F        g120<8,8,1>F                    { align1 1H };
mov(16)         g126<1>F        g18<8,8,1>F                     { align1 1H };
sendc(16)       null<1>UW       g116<8,8,1>F    0x980b1001
                            render MsgDesc: RT write SIMD16 LastRT Surface = 1 mlen 12 rlen 0 { align1 1H EOT };
