// Пиксельный шейдер «залить цветом», SIMD16 (16 пикселей за поток), Haswell.
// Цвет — константа: R, G, B, A по два регистра (16 float) в g120..g127,
// затем запись в render target 0 из binding table. Шейдер завершает поток (EOT).
// Сборка: build/mesa/bin/elk_asm -g hsw -t c_literal fill_ps.asm
mov(16)         g120<1>F        0x3f800000F      /* 1.0 — красный */   { align1 1H };
mov(16)         g122<1>F        0x3f000000F      /* 0.5 — зелёный */   { align1 1H };
mov(16)         g124<1>F        0x0F             /* 0 — синий */       { align1 1H };
mov(16)         g126<1>F        0x3f800000F      /* 1.0 — альфа */     { align1 1H };
sendc(16)       null<1>UW       g120<8,8,1>F    0x90031000
                            render MsgDesc: RT write SIMD16 LastRT Surface = 0 mlen 8 rlen 0 { align1 1H EOT };
