// Пиксельный шейдер пути с вершинным шейдером (vs.asm), SIMD16, Haswell:
// вырезы (проверка альфы > 0.5).
// Атрибуты (плоскости от SBE с g6):
//   0 = (u, v, яркость, слой)      g6.0 g6.4 g7.0 g7.4
//   1 = (туман, w, zk, zb)         g8.0 g8.4 g9.0 g9.4
//   2 = небо в строке 0 (R, G, B)  g10.0 g10.4 g11.0
//   3 = прибавка неба на строку    g12.0 g12.4 g13.0
// Барицентрика «с перспективой» (g2..g5): у вершин теперь настоящий w, и
// GPU сам делает перспективу — делить на 1/w в шейдере больше не нужно.
// Небо в этом пикселе = A + B * (y + 0.5): y — из координат подспанов в g1
// (как gl_FragCoord.y у Mesa). Цвет = тексель * яркость, затем туман:
// c + (небо - c) * sat(туман). Альфа — альфа текселя.
// Два выхода, оба с заголовком (Haswell, несколько выходов): кадр и глубина
// для процессора zk * (1/w) + zb.
// Вырезы: проверка альфы смотрит на альфу выхода 0, поэтому второму выходу
// она передаётся явно — бит 11 слова 0 заголовка и два регистра альфы
// сразу после заголовка (как world_cut_ps.asm, Mesa alpha_test_replicate_alpha).
// Binding table: 0 — кадр, 1 — глубина, 2 — массив текстур.
// Сборка: build/mesa/bin/elk_asm -g hsw -t c_literal vs_cut_ps.asm
pln(16)         g20<1>F         g6<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g22<1>F         g6.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln(16)         g24<1>F         g7<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g26<1>F         g7.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln.sat(16)     g28<1>F         g8<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g30<1>F         g8.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln(16)         g32<1>F         g9<0,1,0>F      g2<8,8,1>F      { align1 1H };
pln(16)         g34<1>F         g9.4<0,1,0>F    g2<8,8,1>F      { align1 1H };
pln(16)         g40<1>F         g10<0,1,0>F     g2<8,8,1>F      { align1 1H };
pln(16)         g42<1>F         g10.4<0,1,0>F   g2<8,8,1>F      { align1 1H };
pln(16)         g44<1>F         g11<0,1,0>F     g2<8,8,1>F      { align1 1H };
pln(16)         g46<1>F         g12<0,1,0>F     g2<8,8,1>F      { align1 1H };
pln(16)         g48<1>F         g12.4<0,1,0>F   g2<8,8,1>F      { align1 1H };
pln(16)         g50<1>F         g13<0,1,0>F     g2<8,8,1>F      { align1 1H };
add(16)         g36<1>UW        g1.5<2,4,0>UW   0x11001100V     { align1 1H };
mov(16)         g38<1>F         g36<8,8,1>UW                    { align1 1H };
add(16)         g38<1>F         g38<8,8,1>F     0x3f000000F     { align1 1H };
mul(16)         g46<1>F         g46<8,8,1>F     g38<8,8,1>F     { align1 1H };
mul(16)         g48<1>F         g48<8,8,1>F     g38<8,8,1>F     { align1 1H };
mul(16)         g50<1>F         g50<8,8,1>F     g38<8,8,1>F     { align1 1H };
add(16)         g40<1>F         g40<8,8,1>F     g46<8,8,1>F     { align1 1H };
add(16)         g42<1>F         g42<8,8,1>F     g48<8,8,1>F     { align1 1H };
add(16)         g44<1>F         g44<8,8,1>F     g50<8,8,1>F     { align1 1H };
mov(16)         g60<1>F         g20<8,8,1>F                     { align1 1H };
mov(16)         g62<1>F         g22<8,8,1>F                     { align1 1H };
mov(16)         g64<1>F         g26<8,8,1>F                     { align1 1H };
send(16)        g70<1>UW        g60<8,8,1>F     0x0c840002
                            sampler MsgDesc: sample SIMD16 Surface = 2 Sampler = 0 mlen 6 rlen 8 { align1 1H };
mul(16)         g80<1>F         g70<8,8,1>F     g24<8,8,1>F     { align1 1H };
mul(16)         g82<1>F         g72<8,8,1>F     g24<8,8,1>F     { align1 1H };
mul(16)         g84<1>F         g74<8,8,1>F     g24<8,8,1>F     { align1 1H };
add(16)         g86<1>F         g40<8,8,1>F     -g80<8,8,1>F    { align1 1H };
add(16)         g88<1>F         g42<8,8,1>F     -g82<8,8,1>F    { align1 1H };
add(16)         g90<1>F         g44<8,8,1>F     -g84<8,8,1>F    { align1 1H };
mul(16)         g86<1>F         g86<8,8,1>F     g28<8,8,1>F     { align1 1H };
mul(16)         g88<1>F         g88<8,8,1>F     g28<8,8,1>F     { align1 1H };
mul(16)         g90<1>F         g90<8,8,1>F     g28<8,8,1>F     { align1 1H };
mov(16)         g100<1>UD       g0<8,8,1>UD                     { align1 WE_all 1H };
add(16)         g102<1>F        g80<8,8,1>F     g86<8,8,1>F     { align1 1H };
add(16)         g104<1>F        g82<8,8,1>F     g88<8,8,1>F     { align1 1H };
add(16)         g106<1>F        g84<8,8,1>F     g90<8,8,1>F     { align1 1H };
mov(16)         g108<1>F        g76<8,8,1>F                     { align1 1H };
sendc(16)       null<1>UW       g100<8,8,1>F    0x140b0000
                            render MsgDesc: RT write SIMD16 Surface = 0 mlen 10 rlen 0 { align1 1H };
math inv(16)    g92<1>F         g30<8,8,1>F     null<8,8,1>F    { align1 1H };
mul(16)         g94<1>F         g92<8,8,1>F     g32<8,8,1>F     { align1 1H };
mov(16)         g116<1>UD       g0<8,8,1>UD                     { align1 WE_all 1H };
mov(1)          g116.2<1>UD     0x00000001UD                    { align1 WE_all 1N };
or(1)           g116<1>UD       g116<0,1,0>UD   0x00000800UD    { align1 WE_all 1N };
mov(16)         g118<1>F        g76<8,8,1>F                     { align1 1H };
add(16)         g120<1>F        g94<8,8,1>F     g34<8,8,1>F     { align1 1H };
mov(16)         g122<1>F        g120<8,8,1>F                    { align1 1H };
mov(16)         g124<1>F        g120<8,8,1>F                    { align1 1H };
mov(16)         g126<1>F        g76<8,8,1>F                     { align1 1H };
sendc(16)       null<1>UW       g116<8,8,1>F    0x980b1001
                            render MsgDesc: RT write SIMD16 LastRT Surface = 1 mlen 12 rlen 0 { align1 1H EOT };
