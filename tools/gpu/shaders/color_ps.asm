// Пиксельный шейдер «цвет из вершин», SIMD16, Haswell.
// Атрибут 0 вершины — (R, G, B, A). Аппаратура раздаёт потоку плоскости
// каждого канала с g6 (по 4 float на канал: g6.0 — R, g6.4 — G, g7.0 — B),
// барицентрику пикселей (с учётом перспективы) — в g2..g5; pln считает
// значение канала в каждом из 16 пикселей одной инструкцией.
// Сборка: build/mesa/bin/elk_asm -g hsw -t c_literal color_ps.asm
pln(16)         g120<1>F        g6<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g122<1>F        g6.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln(16)         g124<1>F        g7<0,1,0>F      g2<8,8,1>F      { align1 1H };
mov(16)         g126<1>F        0x3f800000F      /* 1.0 — альфа */     { align1 1H };
sendc(16)       null<1>UW       g120<8,8,1>F    0x90031000
                            render MsgDesc: RT write SIMD16 LastRT Surface = 0 mlen 8 rlen 0 { align1 1H EOT };
