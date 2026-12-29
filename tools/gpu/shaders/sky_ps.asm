// Пиксельный шейдер неба, SIMD16, Haswell. Небо рисуется последним — только
// там, где мир ничего не нарисовал (глубина «равно бесконечности»), — поэтому
// ему не нужны ни текстура, ни туман: цвет неба вершины (атрибут 2 —
// g10.0, g10.4, g11.0), интерполированный по экрану. Второй выход (глубина
// для программы) — 0, «бесконечность». Оба сообщения с заголовком, как у
// шейдера мира (несколько выходов на Haswell — только так).
// Сборка: build/mesa/bin/elk_asm -g hsw -t c_literal sky_ps.asm
mov(16)         g100<1>UD       g0<8,8,1>UD                     { align1 WE_all 1H };
pln(16)         g102<1>F        g10<0,1,0>F     g2<8,8,1>F      { align1 1H };
pln(16)         g104<1>F        g10.4<0,1,0>F   g2<8,8,1>F      { align1 1H };
pln(16)         g106<1>F        g11<0,1,0>F     g2<8,8,1>F      { align1 1H };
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
