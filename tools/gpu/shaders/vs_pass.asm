// Диагностика вершинного шейдера (gputest vs): без констант. Позиция — из
// вершины как есть (она уже в координатах отсечения), атрибуты — постоянные:
// туман 1, небо — пурпурное. Нарисовался пурпур — VS, отсечение и растр
// работают, и если обычный VS не рисует — виноваты константы.
// Перед записью в URB — маски каналов в слове 5 заголовка (Mesa,
// elk_urb_WRITE: «Enable Channel Masks in the URB_WRITE_HWORD message
// header», gen7+). Без неё запись не пишет ни одного канала: VUE пуст, и
// на ноутбуке все стадии с VS не рисовали ничего.
// Сборка: build/mesa/bin/elk_asm -g hsw -t c_literal vs_pass.asm
mov(8)          g113<1>UD       g0<4>UD                         { align16 WE_all 1Q };
or(1)           g113.5<1>UD     g0.5<0,1,0>UD   0x0000ff00UD    { align1 WE_all 1N };
mov(8)          g114<1>F        0x0F             /* 0 */        { align16 1Q };
mov(8)          g115<1>F        g5<4>F                          { align16 1Q };
mov(8)          g116<1>F        g6<4>F                          { align16 1Q };
mov(8)          g117<1>F        0x3f800000F      /* 1 */        { align16 1Q };
mov(8)          g118<1>.xzF     0x3f800000F      /* 1 */        { align16 1Q };
mov(8)          g118<1>.ywF     0x0F             /* 0 */        { align16 1Q };
mov(8)          g119<1>F        0x0F             /* 0 */        { align16 1Q };
send(8)         null<1>F        g113<4>F        0x8e08c000
                            urb MsgDesc: 0 write HWord interleave complete mlen 7 rlen 0 { align16 1Q EOT };
