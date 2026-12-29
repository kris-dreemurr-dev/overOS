// Пиксельный шейдер неба пути с вершинным шейдером (vs.asm), SIMD16,
// Haswell. Небо рисуется после мира — только там, где глубина осталась
// такой, какой её оставила очистка (режим SKYLAST: проверка «равно»), —
// поэтому ему не нужны ни текстура, ни туман: только цвет неба в строке.
// Атрибуты — как у vs_ps.asm: 2 = небо в строке 0 (g10.0 g10.4 g11.0),
// 3 = прибавка на строку (g12.0 g12.4 g13.0); небо = A + B * (y + 0.5),
// y — из координат подспанов в g1. Второй выход (глубина для программы) — 0.
// Оба сообщения с заголовком (несколько выходов на Haswell — только так).
// Сборка: build/mesa/bin/elk_asm -g hsw -t c_literal vs_sky_ps.asm
mov(16)         g100<1>UD       g0<8,8,1>UD                     { align1 WE_all 1H };
add(16)         g36<1>UW        g1.5<2,4,0>UW   0x11001100V     { align1 1H };
mov(16)         g38<1>F         g36<8,8,1>UW                    { align1 1H };
add(16)         g38<1>F         g38<8,8,1>F     0x3f000000F     { align1 1H };
pln(16)         g40<1>F         g10<0,1,0>F     g2<8,8,1>F      { align1 1H };
pln(16)         g42<1>F         g10.4<0,1,0>F   g2<8,8,1>F      { align1 1H };
pln(16)         g44<1>F         g11<0,1,0>F     g2<8,8,1>F      { align1 1H };
pln(16)         g46<1>F         g12<0,1,0>F     g2<8,8,1>F      { align1 1H };
pln(16)         g48<1>F         g12.4<0,1,0>F   g2<8,8,1>F      { align1 1H };
pln(16)         g50<1>F         g13<0,1,0>F     g2<8,8,1>F      { align1 1H };
mul(16)         g46<1>F         g46<8,8,1>F     g38<8,8,1>F     { align1 1H };
mul(16)         g48<1>F         g48<8,8,1>F     g38<8,8,1>F     { align1 1H };
mul(16)         g50<1>F         g50<8,8,1>F     g38<8,8,1>F     { align1 1H };
add(16)         g102<1>F        g40<8,8,1>F     g46<8,8,1>F     { align1 1H };
add(16)         g104<1>F        g42<8,8,1>F     g48<8,8,1>F     { align1 1H };
add(16)         g106<1>F        g44<8,8,1>F     g50<8,8,1>F     { align1 1H };
mov(16)         g108<1>F        0x3f800000F      /* 1.0 */      { align1 1H };
sendc(16)       null<1>UW       g100<8,8,1>F    0x140b0000
                            render MsgDesc: RT write SIMD16 Surface = 0 mlen 10 rlen 0 { align1 1H };
mov(16)         g118<1>UD       g0<8,8,1>UD                     { align1 WE_all 1H };
mov(1)          g118.2<1>UD     0x00000001UD                    { align1 WE_all 1N };
mov(16)         g120<1>F        0x0F             /* 0 */        { align1 1H };
mov(16)         g122<1>F        0x0F                            { align1 1H };
mov(16)         g124<1>F        0x0F                            { align1 1H };
mov(16)         g126<1>F        0x0F                            { align1 1H };
sendc(16)       null<1>UW       g118<8,8,1>F    0x940b1001
                            render MsgDesc: RT write SIMD16 LastRT Surface = 1 mlen 10 rlen 0 { align1 1H EOT };
