// Отладка tex_ps.asm: вместо текселя пишет в пиксель то, что шейдер
// посчитал: R = дробная часть u, G = дробная часть v, B = 1/w (как есть).
// Процессор читает пиксели и сверяет с формулой — видно, где ошибка:
// в интерполяции, в делении или в самом сэмплере.
pln(16)         g20<1>F         g6<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g22<1>F         g6.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln(16)         g24<1>F         g7<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g26<1>F         g7.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
math inv(16)    g28<1>F         g24<8,8,1>F     null<8,8,1>F    { align1 1H };
mul(16)         g113<1>F        g20<8,8,1>F     g28<8,8,1>F     { align1 1H };
mul(16)         g115<1>F        g22<8,8,1>F     g28<8,8,1>F     { align1 1H };
frc(16)         g120<1>F        g113<8,8,1>F                    { align1 1H };
frc(16)         g122<1>F        g115<8,8,1>F                    { align1 1H };
mov(16)         g124<1>F        g24<8,8,1>F                     { align1 1H };
mov(16)         g126<1>F        0x3f800000F      /* 1.0 */      { align1 1H };
sendc(16)       null<1>UW       g120<8,8,1>F    0x90031000
                            render MsgDesc: RT write SIMD16 LastRT Surface = 0 mlen 8 rlen 0 { align1 1H EOT };
