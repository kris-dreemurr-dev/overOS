// Пиксельный шейдер «текстура с перспективой и яркостью», SIMD16, Haswell.
// Атрибут 0 = (u/w, v/w, 1/w, яркость). Барицентрика без перспективы (g2..g5):
// u/w, v/w и 1/w линейны по экрану, перспективу делаем сами — делим, как
// программный движок overCraft. Тексель — сообщение sampler (поверхность 1
// binding table, сэмплер 0: ближайший тексель, повтор), потом умножение на
// яркость (затенение AO) и запись в render target 0.
// Сборка: build/mesa/bin/elk_asm -g hsw -t c_literal tex_ps.asm
pln(16)         g20<1>F         g6<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g22<1>F         g6.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln(16)         g24<1>F         g7<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g26<1>F         g7.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
math inv(16)    g28<1>F         g24<8,8,1>F     null<8,8,1>F    { align1 1H };
mul(16)         g113<1>F        g20<8,8,1>F     g28<8,8,1>F     { align1 1H };
mul(16)         g115<1>F        g22<8,8,1>F     g28<8,8,1>F     { align1 1H };
send(16)        g12<1>UW        g113<8,8,1>F    0x08840001
                            sampler MsgDesc: sample SIMD16 Surface = 1 Sampler = 0 mlen 4 rlen 8 { align1 1H };
mul(16)         g120<1>F        g12<8,8,1>F     g26<8,8,1>F     { align1 1H };
mul(16)         g122<1>F        g14<8,8,1>F     g26<8,8,1>F     { align1 1H };
mul(16)         g124<1>F        g16<8,8,1>F     g26<8,8,1>F     { align1 1H };
mov(16)         g126<1>F        0x3f800000F      /* 1.0 — альфа */     { align1 1H };
sendc(16)       null<1>UW       g120<8,8,1>F    0x90031000
                            render MsgDesc: RT write SIMD16 LastRT Surface = 0 mlen 8 rlen 0 { align1 1H EOT };
