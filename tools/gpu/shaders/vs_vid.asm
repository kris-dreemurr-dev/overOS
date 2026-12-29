// Диагностика вершинного шейдера (gputest vs): без буфера вершин и без
// констант. VF кладёт в g5.x номер вершины (STORE_VID), из него — большой
// треугольник на весь экран: 0 -> (-1, -1), 1 -> (3, -1), 2 -> (-1, 3),
// z = 0.5, w = 1 (x = 4f(2 - f) - 1, y = 2f(f - 1) - 1). Атрибуты — как у
// vs_pass.asm: туман 1, небо пурпурное. Нарисовался пурпур — VS, URB,
// отсечение и растр работают, и если vs_pass не рисует — виновата выборка
// вершин из буфера (VERTEX_BUFFERS/VERTEX_ELEMENTS).
// Перед записью в URB — маски каналов в слове 5 заголовка (Mesa,
// elk_urb_WRITE: «Enable Channel Masks in the URB_WRITE_HWORD message
// header», gen7+). Без неё запись не пишет ни одного канала: VUE пуст, и
// на ноутбуке все стадии с VS не рисовали ничего.
// Сборка: build/mesa/bin/elk_asm -g hsw -t c_literal vs_vid.asm
mov(8)          g113<1>UD       g0<4>UD                         { align16 WE_all 1Q };
or(1)           g113.5<1>UD     g0.5<0,1,0>UD   0x0000ff00UD    { align1 WE_all 1N };
mov(8)          g114<1>F        0x0F             /* 0 */        { align16 1Q };
mov(8)          g10<1>.xF       g5<4>.xUD                       { align16 1Q };
add(8)          g11<1>.xF       -g10<4>.xF      0x40000000F  /* 2 */ { align16 1Q };
mul(8)          g11<1>.xF       g11<4>.xF       g10<4>.xF       { align16 1Q };
mul(8)          g11<1>.xF       g11<4>.xF       0x40800000F  /* 4 */ { align16 1Q };
add(8)          g115<1>.xF      g11<4>.xF       0xbf800000F  /* -1 */ { align16 1Q };
add(8)          g12<1>.xF       g10<4>.xF       0xbf800000F  /* -1 */ { align16 1Q };
mul(8)          g12<1>.xF       g12<4>.xF       g10<4>.xF       { align16 1Q };
mul(8)          g12<1>.xF       g12<4>.xF       0x40000000F  /* 2 */ { align16 1Q };
add(8)          g115<1>.yF      g12<4>.xF       0xbf800000F  /* -1 */ { align16 1Q };
mov(8)          g115<1>.zF      0x3f000000F      /* 0.5 */      { align16 1Q };
mov(8)          g115<1>.wF      0x3f800000F      /* 1 */        { align16 1Q };
mov(8)          g116<1>F        0x0F             /* 0 */        { align16 1Q };
mov(8)          g117<1>F        0x3f800000F      /* 1 */        { align16 1Q };
mov(8)          g118<1>.xzF     0x3f800000F      /* 1 */        { align16 1Q };
mov(8)          g118<1>.ywF     0x0F             /* 0 */        { align16 1Q };
mov(8)          g119<1>F        0x0F             /* 0 */        { align16 1Q };
send(8)         null<1>F        g113<4>F        0x8e08c000
                            urb MsgDesc: 0 write HWord interleave complete mlen 7 rlen 0 { align16 1Q EOT };
