// Over ASM Studio (ovasm.prg) — встроенный x86-64 ассемблер + редактор для overOS.
// Собирает .asm напрямую в запускаемый .prg (64-байтный заголовок DPRG + машинный код),
// показывает байты в реальном времени и умеет открывать результат в Over Hex Reader.
#include <stdint.h>
#include <stddef.h>
#include "libui/ui.h"
#include "libui/libui_ll.h"

#define WIN_W       820
#define WIN_H       520
#define TOOLBAR_H   40
#define PATHBAR_H   34
#define LOG_H       54
#define STATUS_H    24
#define LINE_H      18
#define GUTTER_W    44
#define PREVIEW_W   236

#define EDIT_Y      (TOOLBAR_H + PATHBAR_H)
#define BASE_VADDR  0x0000004000000000ULL

#define MAX_SRC     (32 * 1024)
#define MAX_CODE    (32 * 1024)
#define MAX_LABELS  256

// Цвета подсветки ASM
#define COL_COMMENT 0x6D7882
#define COL_LABEL   0x5BE38A
#define COL_MNEM    0x61C2F2
#define COL_DIR     0xE5A94C
#define COL_STR     0xE07A5F
#define COL_SEP     0x32383E

static const uint16_t icon_ovasm[16] = {
    0b0000000000000000,
    0b0001001001001000,
    0b0001001001001000,
    0b0011111111111100,
    0b1110000000000111,
    0b0010110000000100,
    0b0010001100000100,
    0b1110110001110111,
    0b0010000000000100,
    0b0010000000000100,
    0b1110000000000111,
    0b0011111111111100,
    0b0001001001001000,
    0b0001001001001000,
    0b0000000000000000,
    0b0000000000000000,
};

// Стартовый рабочий пример под overOS (сисколлы int 0x80 из ovos.h)
static const char DEFAULT_ASM[] =
    "; Over ASM Studio -- x86-64 ассемблер прямо в overOS!\n"
    "; Сисколлы overOS (int 0x80): rax=номер, rbx/rcx/rdx=аргументы\n"
    ";   0 = exit(rbx=code)\n"
    ";   1 = print_color(rbx=str, rcx=0x00RRGGBB)\n"
    "\n"
    "_start:\n"
    "    mov rax, 1          ; sys_print_color\n"
    "    mov rbx, msg        ; адрес строки\n"
    "    mov rcx, 0x005BE38A ; зелёный цвет\n"
    "    int 0x80\n"
    "\n"
    "    mov rax, 0          ; sys_exit\n"
    "    xor rbx, rbx        ; код возврата 0\n"
    "    int 0x80\n"
    "\n"
    "msg:\n"
    "    db \"Hello from Over ASM!\", 10, 0\n";

static char s_src[MAX_SRC];
static int  s_len      = 0;
static int  s_cursor   = 0;
static int  s_scroll   = 0;
static int  s_modified = 0;

static char s_asm_path[256] = "/home/hello.asm";
static char s_prg_path[256] = "/home/hello.prg";
static char s_log1[128]     = "Нажми 'Собрать .prg' — соберём рабочий бинарник DPRG!";
static char s_log2[128]     = "Запускать консольный .prg удобно в ovterm или через 'Запустить'.";
static int  s_log_err       = 0;

// Буфер сгенерированного машинного кода
static uint8_t s_code[MAX_CODE];
static int     s_code_len   = 0;
static uint64_t s_entry_va  = BASE_VADDR;

typedef struct {
    char     name[48];
    uint64_t addr;
} label_t;

static label_t s_labels[MAX_LABELS];
static int     s_nlabels = 0;

// --- Утилиты строк ---
static const char HEX_D[] = "0123456789ABCDEF";

static int c_isspace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int c_isalpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '.'; }
static int c_isalnum(char c) { return c_isalpha(c) || (c >= '0' && c <= '9'); }
static char c_lower(char c)  { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static int str_eq_ci(const char* a, const char* b) {
    while (*a && *b) {
        if (c_lower(*a) != c_lower(*b)) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

static int str_eq(const char* a, const char* b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

static int str_app(char* dst, int pos, int cap, const char* src) {
    while (*src && pos < cap - 1) dst[pos++] = *src++;
    dst[pos] = '\0';
    return pos;
}

static void fmt_hex8(uint8_t v, char* out) {
    out[0] = HEX_D[(v >> 4) & 0xF];
    out[1] = HEX_D[v & 0xF];
    out[2] = '\0';
}

static void fmt_hex16(uint16_t v, char* out) {
    out[0] = HEX_D[(v >> 12) & 0xF];
    out[1] = HEX_D[(v >> 8)  & 0xF];
    out[2] = HEX_D[(v >> 4)  & 0xF];
    out[3] = HEX_D[v & 0xF];
    out[4] = '\0';
}

// =============================================================================
//  2-ПРОХОДНЫЙ x86-64 АССЕМБЛЕР
// =============================================================================

static int find_label(const char* name, uint64_t* out) {
    for (int i = 0; i < s_nlabels; i++) {
        if (str_eq(s_labels[i].name, name)) {
            if (out) *out = s_labels[i].addr;
            return 1;
        }
    }
    return 0;
}

static int add_label(const char* name, uint64_t addr) {
    if (find_label(name, NULL)) return 0;
    if (s_nlabels >= MAX_LABELS) return 0;
    ov_strlcpy(s_labels[s_nlabels].name, name, sizeof(s_labels[0].name));
    s_labels[s_nlabels].addr = addr;
    s_nlabels++;
    return 1;
}

static int parse_reg64(const char* s) {
    static const char* const regs[16] = {
        "rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi",
        "r8","r9","r10","r11","r12","r13","r14","r15"
    };
    for (int i = 0; i < 16; i++) {
        if (str_eq_ci(s, regs[i])) return i;
    }
    return -1;
}

static int parse_number(const char* s, uint64_t* out) {
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    if (!*s) return 0;

    uint64_t val = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        if (!*s) return 0;
        while (*s) {
            char c = *s++;
            int d = -1;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
            else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
            else return 0;
            val = (val << 4) | (uint64_t)d;
        }
    } else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
        s += 2;
        if (!*s) return 0;
        while (*s) {
            if (*s != '0' && *s != '1') return 0;
            val = (val << 1) | (uint64_t)(*s++ - '0');
        }
    } else if (s[0] >= '0' && s[0] <= '9') {
        while (*s) {
            if (*s < '0' || *s > '9') return 0;
            val = val * 10 + (uint64_t)(*s++ - '0');
        }
    } else {
        return 0;
    }
    *out = neg ? (uint64_t)(-(int64_t)val) : val;
    return 1;
}

static int parse_imm_or_label(const char* s, int pass, uint64_t* out) {
    if (parse_number(s, out)) return 1;
    if (find_label(s, out)) return 1;
    if (pass == 1 && c_isalpha(s[0])) {
        *out = BASE_VADDR; // на 1-м проходе адрес ещё неизвестен, важен только размер
        return 1;
    }
    return 0;
}

static void emit8(int pass, int* pc, uint8_t b) {
    if (pass == 2 && *pc < MAX_CODE) s_code[*pc] = b;
    (*pc)++;
}

static void emit16(int pass, int* pc, uint16_t v) {
    emit8(pass, pc, (uint8_t)(v & 0xFF));
    emit8(pass, pc, (uint8_t)((v >> 8) & 0xFF));
}

static void emit32(int pass, int* pc, uint32_t v) {
    for (int i = 0; i < 4; i++) emit8(pass, pc, (uint8_t)((v >> (i * 8)) & 0xFF));
}

static void emit64(int pass, int* pc, uint64_t v) {
    for (int i = 0; i < 8; i++) emit8(pass, pc, (uint8_t)((v >> (i * 8)) & 0xFF));
}

static uint8_t rex_byte(int w, int r, int b) {
    return (uint8_t)(0x40 | (w ? 8 : 0) | ((r >= 8) ? 4 : 0) | ((b >= 8) ? 1 : 0));
}

static void trim_token(const char* a, const char* b, char* out, int cap) {
    while (a < b && c_isspace(*a)) a++;
    while (b > a && c_isspace(*(b - 1))) b--;
    int n = (int)(b - a);
    if (n >= cap) n = cap - 1;
    for (int i = 0; i < n; i++) out[i] = a[i];
    out[n] = '\0';
}

static void set_asm_err(int line_no, const char* msg) {
    char nbuf[12];
    ui_itoa(line_no, nbuf);
    int p = 0;
    s_log1[0] = '\0';
    p = str_app(s_log1, p, sizeof(s_log1), "Ошибка (строка ");
    p = str_app(s_log1, p, sizeof(s_log1), nbuf);
    p = str_app(s_log1, p, sizeof(s_log1), "): ");
    str_app(s_log1, p, sizeof(s_log1), msg);
    s_log2[0] = '\0';
    s_log_err = 1;
}

static int assemble_line(const char* line, int line_no, int pass, int* pc) {
    // Убираем комментарий ';' вне кавычек
    char clean[256];
    int ci = 0, in_str = 0;
    for (int i = 0; line[i] && ci < 255; i++) {
        char c = line[i];
        if (c == '"') in_str = !in_str;
        if (!in_str && c == ';') break;
        clean[ci++] = c;
    }
    clean[ci] = '\0';

    const char* p = clean;
    while (*p && c_isspace(*p)) p++;
    if (!*p) return 1;

    // Проверяем метку вида "name:"
    const char* q = p;
    while (*q && c_isalnum(*q)) q++;
    if (*q == ':' && q > p) {
        char lbl[48];
        trim_token(p, q, lbl, sizeof(lbl));
        if (pass == 1) {
            if (!add_label(lbl, BASE_VADDR + (uint64_t)(*pc))) {
                set_asm_err(line_no, "повторная или лишняя метка");
                return 0;
            }
        }
        p = q + 1;
        while (*p && c_isspace(*p)) p++;
        if (!*p) return 1;
    }

    // Читаем мнемонику / директиву
    const char* m0 = p;
    while (*p && !c_isspace(*p)) p++;
    char mnem[24];
    trim_token(m0, p, mnem, sizeof(mnem));
    while (*p && c_isspace(*p)) p++;

    // Директивы данных: db / dw / dd / dq
    if (str_eq_ci(mnem, "db") || str_eq_ci(mnem, "dw") ||
        str_eq_ci(mnem, "dd") || str_eq_ci(mnem, "dq")) {
        int elem_sz = str_eq_ci(mnem, "db") ? 1 : str_eq_ci(mnem, "dw") ? 2 :
                      str_eq_ci(mnem, "dd") ? 4 : 8;
        while (*p) {
            while (*p && c_isspace(*p)) p++;
            if (!*p) break;
            if (*p == '"') {
                if (elem_sz != 1) { set_asm_err(line_no, "строки поддерживаются только в db"); return 0; }
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\' && p[1]) {
                        p++;
                        if (*p == 'n') emit8(pass, pc, '\n');
                        else if (*p == 'r') emit8(pass, pc, '\r');
                        else if (*p == 't') emit8(pass, pc, '\t');
                        else if (*p == '0') emit8(pass, pc, 0);
                        else emit8(pass, pc, (uint8_t)*p);
                        p++;
                    } else {
                        emit8(pass, pc, (uint8_t)*p++);
                    }
                }
                if (*p != '"') { set_asm_err(line_no, "незакрытая строка"); return 0; }
                p++;
            } else {
                const char* e = p;
                while (*e && *e != ',') e++;
                char tok[64];
                trim_token(p, e, tok, sizeof(tok));
                uint64_t val = 0;
                if (!parse_imm_or_label(tok, pass, &val)) {
                    set_asm_err(line_no, "неизвестное число или метка в данных");
                    return 0;
                }
                if (elem_sz == 1) emit8(pass, pc, (uint8_t)val);
                else if (elem_sz == 2) emit16(pass, pc, (uint16_t)val);
                else if (elem_sz == 4) emit32(pass, pc, (uint32_t)val);
                else emit64(pass, pc, val);
                p = e;
            }
            while (*p && c_isspace(*p)) p++;
            if (*p == ',') p++;
        }
        return 1;
    }

    // Безоперандные инструкции
    if (str_eq_ci(mnem, "nop"))     { emit8(pass, pc, 0x90); return 1; }
    if (str_eq_ci(mnem, "ret"))     { emit8(pass, pc, 0xC3); return 1; }
    if (str_eq_ci(mnem, "cli"))     { emit8(pass, pc, 0xFA); return 1; }
    if (str_eq_ci(mnem, "sti"))     { emit8(pass, pc, 0xFB); return 1; }
    if (str_eq_ci(mnem, "hlt"))     { emit8(pass, pc, 0xF4); return 1; }
    if (str_eq_ci(mnem, "syscall")) { emit8(pass, pc, 0x0F); emit8(pass, pc, 0x05); return 1; }

    // Делим операнды по запятой
    char op1[64] = "", op2[64] = "";
    const char* comma = p;
    while (*comma && *comma != ',') comma++;
    if (*comma == ',') {
        trim_token(p, comma, op1, sizeof(op1));
        const char* end = comma + 1;
        while (*end) end++;
        trim_token(comma + 1, end, op2, sizeof(op2));
    } else {
        const char* end = p;
        while (*end) end++;
        trim_token(p, end, op1, sizeof(op1));
    }

    // Однооперандные инструкции
    if (str_eq_ci(mnem, "int")) {
        uint64_t v = 0;
        if (!parse_number(op1, &v) || v > 255) { set_asm_err(line_no, "int ждёт номер 0..255"); return 0; }
        emit8(pass, pc, 0xCD);
        emit8(pass, pc, (uint8_t)v);
        return 1;
    }
    if (str_eq_ci(mnem, "push") || str_eq_ci(mnem, "pop")) {
        int r = parse_reg64(op1);
        if (r < 0) { set_asm_err(line_no, "push/pop ждёт 64-бит регистр"); return 0; }
        if (r >= 8) emit8(pass, pc, 0x41);
        emit8(pass, pc, (uint8_t)((str_eq_ci(mnem, "push") ? 0x50 : 0x58) + (r & 7)));
        return 1;
    }
    if (str_eq_ci(mnem, "inc") || str_eq_ci(mnem, "dec")) {
        int r = parse_reg64(op1);
        if (r < 0) { set_asm_err(line_no, "inc/dec ждёт 64-бит регистр"); return 0; }
        emit8(pass, pc, rex_byte(1, 0, r));
        emit8(pass, pc, 0xFF);
        emit8(pass, pc, (uint8_t)((str_eq_ci(mnem, "inc") ? 0xC0 : 0xC8) | (r & 7)));
        return 1;
    }
    if (str_eq_ci(mnem, "jmp") || str_eq_ci(mnem, "call")) {
        uint64_t target = 0;
        if (!parse_imm_or_label(op1, pass, &target)) { set_asm_err(line_no, "неизвестная метка перехода"); return 0; }
        int64_t rel = (int64_t)target - (int64_t)(BASE_VADDR + (uint64_t)(*pc) + 5);
        emit8(pass, pc, str_eq_ci(mnem, "jmp") ? 0xE9 : 0xE8);
        emit32(pass, pc, (uint32_t)(int32_t)rel);
        return 1;
    }
    // Условные переходы jcc rel32
    {
        uint8_t cc = 0;
        if (str_eq_ci(mnem, "je") || str_eq_ci(mnem, "jz"))       cc = 0x84;
        else if (str_eq_ci(mnem, "jne") || str_eq_ci(mnem, "jnz")) cc = 0x85;
        else if (str_eq_ci(mnem, "jl"))                           cc = 0x8C;
        else if (str_eq_ci(mnem, "jge"))                          cc = 0x8D;
        else if (str_eq_ci(mnem, "jle"))                          cc = 0x8E;
        else if (str_eq_ci(mnem, "jg"))                           cc = 0x8F;
        if (cc) {
            uint64_t target = 0;
            if (!parse_imm_or_label(op1, pass, &target)) { set_asm_err(line_no, "неизвестная метка jcc"); return 0; }
            int64_t rel = (int64_t)target - (int64_t)(BASE_VADDR + (uint64_t)(*pc) + 6);
            emit8(pass, pc, 0x0F);
            emit8(pass, pc, cc);
            emit32(pass, pc, (uint32_t)(int32_t)rel);
            return 1;
        }
    }

    // Двухоперандные: mov, add, sub, xor, or, and, cmp
    if (str_eq_ci(mnem, "mov")) {
        int dst = parse_reg64(op1);
        if (dst < 0) { set_asm_err(line_no, "mov: первый операнд должен быть reg64"); return 0; }
        int src = parse_reg64(op2);
        if (src >= 0) {
            emit8(pass, pc, rex_byte(1, src, dst));
            emit8(pass, pc, 0x89);
            emit8(pass, pc, (uint8_t)(0xC0 | ((src & 7) << 3) | (dst & 7)));
            return 1;
        }
        uint64_t imm = 0;
        if (!parse_imm_or_label(op2, pass, &imm)) { set_asm_err(line_no, "mov: неверный второй операнд"); return 0; }
        emit8(pass, pc, rex_byte(1, 0, dst));
        emit8(pass, pc, (uint8_t)(0xB8 + (dst & 7)));
        emit64(pass, pc, imm);
        return 1;
    }

    {
        uint8_t alu_op = 0, alu_ext = 0xFF;
        if (str_eq_ci(mnem, "add"))      { alu_op = 0x01; alu_ext = 0; }
        else if (str_eq_ci(mnem, "or"))  { alu_op = 0x09; alu_ext = 1; }
        else if (str_eq_ci(mnem, "and")) { alu_op = 0x21; alu_ext = 4; }
        else if (str_eq_ci(mnem, "sub")) { alu_op = 0x29; alu_ext = 5; }
        else if (str_eq_ci(mnem, "xor")) { alu_op = 0x31; alu_ext = 6; }
        else if (str_eq_ci(mnem, "cmp")) { alu_op = 0x39; alu_ext = 7; }

        if (alu_ext != 0xFF) {
            int dst = parse_reg64(op1);
            if (dst < 0) { set_asm_err(line_no, "ALU: первый операнд должен быть reg64"); return 0; }
            int src = parse_reg64(op2);
            if (src >= 0) {
                emit8(pass, pc, rex_byte(1, src, dst));
                emit8(pass, pc, alu_op);
                emit8(pass, pc, (uint8_t)(0xC0 | ((src & 7) << 3) | (dst & 7)));
                return 1;
            }
            uint64_t imm = 0;
            if (!parse_imm_or_label(op2, pass, &imm)) { set_asm_err(line_no, "ALU: неверный второй операнд"); return 0; }
            emit8(pass, pc, rex_byte(1, 0, dst));
            emit8(pass, pc, 0x81);
            emit8(pass, pc, (uint8_t)(0xC0 | (alu_ext << 3) | (dst & 7)));
            emit32(pass, pc, (uint32_t)imm);
            return 1;
        }
    }

    set_asm_err(line_no, "неизвестная инструкция");
    return 0;
}

static int run_assemble(int write_prg) {
    s_nlabels = 0;
    s_log_err = 0;

    for (int pass = 1; pass <= 2; pass++) {
        int pc = 0;
        int line_no = 1;
        int i = 0;
        while (i <= s_len) {
            char line[256];
            int li = 0;
            while (i < s_len && s_src[i] != '\n') {
                if (s_src[i] != '\r' && li < 255) line[li++] = s_src[i];
                i++;
            }
            line[li] = '\0';
            if (!assemble_line(line, line_no, pass, &pc)) return 0;
            if (pc >= MAX_CODE) { set_asm_err(line_no, "код превышает 32 КБ"); return 0; }
            line_no++;
            i++;
        }
        s_code_len = pc;
    }

    s_entry_va = BASE_VADDR;
    find_label("_start", &s_entry_va);

    if (!write_prg) return 1;

    // Упаковываем 64-байтный заголовок DPRG + s_code
    static uint8_t out_buf[64 + MAX_CODE];
    for (int i = 0; i < 64; i++) out_buf[i] = 0;
    out_buf[0] = 'D'; out_buf[1] = 'P'; out_buf[2] = 'R'; out_buf[3] = 'G';
    // version = 1
    out_buf[4] = 1;
    uint64_t fields[7] = {
        BASE_VADDR,                // load_vaddr
        s_entry_va,                // entry_point
        (uint64_t)s_code_len,      // code_size
        65536ULL,                  // bss_size
        512ULL * 1024ULL,          // stack_size
        0ULL,                      // is_desktop = 0
        0ULL                       // res_off = 0
    };
    for (int f = 0; f < 7; f++) {
        uint64_t v = fields[f];
        for (int b = 0; b < 8; b++) out_buf[8 + f * 8 + b] = (uint8_t)((v >> (b * 8)) & 0xFF);
    }
    for (int i = 0; i < s_code_len; i++) out_buf[64 + i] = s_code[i];

    int total_sz = 64 + s_code_len;
    int fd = ov_open(s_prg_path, OV_O_WRONLY | OV_O_CREAT);
    if (fd < 0) {
        ov_strlcpy(s_log1, "Ошибка: не удалось создать выходной .prg", sizeof(s_log1));
        s_log2[0] = '\0';
        s_log_err = 1;
        return 0;
    }
    int64_t wr = ov_write(fd, out_buf, (uint64_t)total_sz);
    ov_close(fd);
    if (wr != total_sz) {
        ov_strlcpy(s_log1, "Ошибка записи .prg на диск", sizeof(s_log1));
        s_log2[0] = '\0';
        s_log_err = 1;
        return 0;
    }

    char n1[12], n2[12], n3[12];
    ui_itoa(s_code_len, n1);
    ui_itoa(total_sz, n2);
    ui_itoa(s_nlabels, n3);
    int p = 0;
    s_log1[0] = '\0';
    p = str_app(s_log1, p, sizeof(s_log1), "Собрано OK: ");
    p = str_app(s_log1, p, sizeof(s_log1), s_prg_path);
    p = str_app(s_log1, p, sizeof(s_log1), " (код ");
    p = str_app(s_log1, p, sizeof(s_log1), n1);
    p = str_app(s_log1, p, sizeof(s_log1), " Б, всего ");
    p = str_app(s_log1, p, sizeof(s_log1), n2);
    str_app(s_log1, p, sizeof(s_log1), " Б)");

    p = 0;
    s_log2[0] = '\0';
    p = str_app(s_log2, p, sizeof(s_log2), "Меток: ");
    p = str_app(s_log2, p, sizeof(s_log2), n3);
    str_app(s_log2, p, sizeof(s_log2), " | Нажми 'В Hex' чтобы посмотреть байты или 'Запустить'!");
    return 1;
}

// =============================================================================
//  ПРОСТОЙ UTF-8 РЕДАКТОР (в духе notepad.c)
// =============================================================================

static int is_cont(char c) { return (((uint8_t)c) & 0xC0) == 0x80; }
static int next_cp(int i) { if (i < s_len) i++; while (i < s_len && is_cont(s_src[i])) i++; return i; }
static int prev_cp(int i) { if (i > 0) i--; while (i > 0 && is_cont(s_src[i])) i--; return i; }
static int line_start(int i) { while (i > 0 && s_src[i - 1] != '\n') i--; return i; }
static int line_end(int i)   { while (i < s_len && s_src[i] != '\n') i++; return i; }

static int col_of(int i) {
    int c = 0;
    for (int p = line_start(i); p < i; p = next_cp(p)) c++;
    return c;
}
static int pos_at_col(int ls, int col) {
    int p = ls, le = line_end(ls);
    while (col-- > 0 && p < le) p = next_cp(p);
    return p;
}
static int line_idx(int pos) {
    int n = 0;
    for (int i = 0; i < pos; i++) if (s_src[i] == '\n') n++;
    return n;
}
static int line_by_idx(int idx) {
    int i = 0;
    while (idx > 0 && i < s_len) { if (s_src[i] == '\n') idx--; i++; }
    return i;
}

static void insert_bytes(const char* b, int n) {
    if (s_len + n >= MAX_SRC - 1) return;
    for (int i = s_len - 1; i >= s_cursor; i--) s_src[i + n] = s_src[i];
    for (int i = 0; i < n; i++) s_src[s_cursor + i] = b[i];
    s_cursor += n;
    s_len += n;
    s_src[s_len] = '\0';
    s_modified = 1;
}

static void delete_range(int a, int b) {
    if (b <= a) return;
    int n = b - a;
    for (int i = a; i + n <= s_len; i++) s_src[i] = s_src[i + n];
    s_len -= n;
    s_cursor = a;
    s_modified = 1;
}

static void load_asm(const char* path) {
    int fd = ov_open(path, OV_O_RDONLY);
    if (fd < 0) {
        ov_strlcpy(s_log1, "Не удалось открыть .asm файл", sizeof(s_log1));
        s_log_err = 1;
        return;
    }
    int64_t rd = ov_read(fd, s_src, MAX_SRC - 1);
    ov_close(fd);
    if (rd < 0) return;
    s_len = (int)rd;
    s_src[s_len] = '\0';
    s_cursor = 0;
    s_scroll = 0;
    s_modified = 0;
    ov_strlcpy(s_log1, "Файл загружен", sizeof(s_log1));
    s_log_err = 0;
    run_assemble(0);
}

static void save_asm(void) {
    int fd = ov_open(s_asm_path, OV_O_WRONLY | OV_O_CREAT);
    if (fd < 0) {
        ov_strlcpy(s_log1, "Не удалось сохранить .asm", sizeof(s_log1));
        s_log_err = 1;
        return;
    }
    int64_t wr = ov_write(fd, s_src, (uint64_t)s_len);
    ov_close(fd);
    if (wr == s_len) {
        s_modified = 0;
        ov_strlcpy(s_log1, "Исходник .asm сохранён", sizeof(s_log1));
        s_log_err = 0;
    }
}

static uint32_t line_color(const char* p, int le_off) {
    int i = 0;
    while (i < le_off && (p[i] == ' ' || p[i] == '\t')) i++;
    if (i >= le_off) return UI_TEXT;
    if (p[i] == ';') return COL_COMMENT;
    // Метка?
    for (int k = i; k < le_off && p[k] != ';' && p[k] != '"'; k++) {
        if (p[k] == ':') return COL_LABEL;
    }
    if ((p[i] == 'd' || p[i] == 'D') && i + 1 < le_off &&
        (p[i + 1] == 'b' || p[i + 1] == 'w' || p[i + 1] == 'd' || p[i + 1] == 'q')) {
        return COL_DIR;
    }
    return UI_TEXT;
}

static void handle_editor_keys(ui_win_t* w) {
    int ctrl = ui_mods(w) & WP_MOD_CTRL;
    if (ctrl && ui_key_pressed(w, 0x1F)) { save_asm(); return; }       // Ctrl+S
    if (ctrl && ui_key_pressed(w, 0x30)) { run_assemble(1); return; }  // Ctrl+B

    if (ui_key_pressed(w, WP_KEY_LEFT))  s_cursor = prev_cp(s_cursor);
    if (ui_key_pressed(w, WP_KEY_RIGHT)) s_cursor = next_cp(s_cursor);
    if (ui_key_pressed(w, WP_KEY_HOME))  s_cursor = line_start(s_cursor);
    if (ui_key_pressed(w, WP_KEY_END))   s_cursor = line_end(s_cursor);
    if (ui_key_pressed(w, WP_KEY_UP)) {
        int ls = line_start(s_cursor);
        if (ls > 0) s_cursor = pos_at_col(line_start(ls - 1), col_of(s_cursor));
    }
    if (ui_key_pressed(w, WP_KEY_DOWN)) {
        int le = line_end(s_cursor);
        if (le < s_len) s_cursor = pos_at_col(le + 1, col_of(s_cursor));
    }
    if (ui_key_pressed(w, WP_KEY_BACKSPACE) && s_cursor > 0) delete_range(prev_cp(s_cursor), s_cursor);
    if (ui_key_pressed(w, WP_KEY_DELETE) && s_cursor < s_len) delete_range(s_cursor, next_cp(s_cursor));
    if (ui_key_pressed(w, WP_KEY_ENTER)) insert_bytes("\n", 1);
    if (ui_key_pressed(w, WP_KEY_TAB))   insert_bytes("    ", 4);

    const char* t = ui_typed(w);
    if (t[0] && !ctrl) insert_bytes(t, ov_strlen(t));
}

int main(void) {
    if (libui_bind() < 0) ov_exit(1);

    // Загружаем стартовый шаблон или переданный файл
    ov_strlcpy(s_src, DEFAULT_ASM, sizeof(s_src));
    s_len = ov_strlen(s_src);
    char arg[256];
    if (ov_get_arg(arg, sizeof(arg)) > 0 && arg[0]) {
        ov_strlcpy(s_asm_path, arg, sizeof(s_asm_path));
        load_asm(s_asm_path);
    } else {
        run_assemble(0);
    }

    ui_app_id("ovasm");
    ui_win_t* w = ui_open("Over ASM Studio", WIN_W, WIN_H, icon_ovasm, WP_FLAG_RESIZABLE);
    if (!w) ov_exit(1);

    int editor_focus = 1;

    while (ui_begin(w, UI_WAIT)) {
        int ww = ui_width(w);
        int wh = ui_height(w);
        int edit_w = ww - PREVIEW_W;
        if (edit_w < 260) edit_w = 260;
        int edit_h = wh - EDIT_Y - LOG_H - STATUS_H;
        if (edit_h < LINE_H) edit_h = LINE_H;
        int visible = edit_h / LINE_H;

        const char* req = ui_open_request(w);
        if (req[0]) {
            ov_strlcpy(s_asm_path, req, sizeof(s_asm_path));
            load_asm(s_asm_path);
        }

        // === 1. ВЕРХНИЙ ТУЛБАР ===
        ui_fill(w, 0, 0, ww, TOOLBAR_H, UI_PANEL);
        ui_hline(w, 0, TOOLBAR_H - 1, ww, UI_BORDER);

        int do_build = ui_button_accent(w, 8,   7, 114, 26, "Собрать .prg");
        int do_hex   = ui_button(w,        128, 7, 74,  26, "В Hex");
        int do_run   = ui_button(w,        208, 7, 94,  26, "Запустить");
        int do_open  = ui_button(w,        312, 7, 82,  26, "Открыть");
        int do_save  = ui_button(w,        400, 7, 92,  26, "Сохранить");

        // === 2. ПАНЕЛЬ ПУТЕЙ (.asm -> .prg) ===
        ui_fill(w, 0, TOOLBAR_H, ww, PATHBAR_H, UI_BG);
        ui_hline(w, 0, EDIT_Y - 1, ww, UI_BORDER);
        ui_text(w, 10, TOOLBAR_H + 8, "ASM:", UI_TEXT_MUTED);
        int half = (ww - 110) / 2;
        if (half < 100) half = 100;
        if (ui_textbox(w, 46, TOOLBAR_H + 4, half, s_asm_path, sizeof(s_asm_path))) do_open = 1;
        ui_text(w, 54 + half, TOOLBAR_H + 8, "PRG:", UI_TEXT_MUTED);
        if (ui_textbox(w, 92 + half, TOOLBAR_H + 4, ww - (100 + half), s_prg_path, sizeof(s_prg_path))) do_build = 1;

        if (do_open)  load_asm(s_asm_path);
        if (do_save)  save_asm();
        if (do_build) run_assemble(1);
        if (do_hex) {
            if (!ui_hand_over("ovhex", s_prg_path)) {
                ov_spawn("/desprogs/ovhex.prg", s_prg_path, (uint64_t)-1);
            }
        }
        if (do_run) {
            if (run_assemble(1)) {
                int pid = ov_spawn(s_prg_path, "", (uint64_t)-1);
                if (pid > 0) {
                    char pb[12]; ui_itoa(pid, pb);
                    int p = 0; s_log2[0] = '\0';
                    p = str_app(s_log2, p, sizeof(s_log2), "Запущен ");
                    p = str_app(s_log2, p, sizeof(s_log2), s_prg_path);
                    p = str_app(s_log2, p, sizeof(s_log2), " (PID ");
                    p = str_app(s_log2, p, sizeof(s_log2), pb);
                    str_app(s_log2, p, sizeof(s_log2), ") — консольный вывод виден в ovterm");
                }
            }
        }

        // === 3. ВВОД В РЕДАКТОРЕ ===
        int cursor_before = s_cursor;
        int edit_click = ui_mouse_clicked(w) && ui_hit(w, 0, EDIT_Y, edit_w, edit_h);
        if (ui_mouse_clicked(w)) editor_focus = edit_click;
        if (editor_focus) handle_editor_keys(w);

        if (edit_click) {
            int ln = s_scroll + (ui_mouse_y(w) - (EDIT_Y + 4)) / LINE_H;
            int col = (ui_mouse_x(w) - (GUTTER_W + 8) + UI_MONO_W / 2) / UI_MONO_W;
            if (col < 0) col = 0;
            int total = line_idx(s_len);
            if (ln > total) ln = total;
            if (ln < 0) ln = 0;
            s_cursor = pos_at_col(line_by_idx(ln), col);
        }

        s_scroll += ui_scroll(w) * 3;
        int cur_line = line_idx(s_cursor);
        if (s_cursor != cursor_before) {
            if (cur_line < s_scroll) s_scroll = cur_line;
            if (cur_line >= s_scroll + visible) s_scroll = cur_line - visible + 1;
        }
        int total_lines = line_idx(s_len) + 1;
        if (s_scroll > total_lines - 1) s_scroll = total_lines - 1;
        if (s_scroll < 0) s_scroll = 0;

        // === 4. ОТРИСОВКА РЕДАКТОРА ===
        ui_fill(w, 0, EDIT_Y, edit_w, edit_h, UI_BG_DARK);
        ui_fill(w, 0, EDIT_Y, GUTTER_W, edit_h, UI_BG);
        ui_fill(w, GUTTER_W, EDIT_Y, 1, edit_h, COL_SEP);

        int p = line_by_idx(s_scroll);
        for (int row = 0; row < visible; row++) {
            int ln = s_scroll + row;
            if (ln >= total_lines) break;
            int y = EDIT_Y + 4 + row * LINE_H;
            char num[12];
            ui_itoa(ln + 1, num);
            ui_text(w, GUTTER_W - 8 - ui_text_width(num), y, num, ln == cur_line ? UI_ACCENT : UI_TEXT_MUTED);

            int le = line_end(p);
            uint32_t lcol = line_color(s_src + p, le - p);
            int x = GUTTER_W + 8;
            int in_comment = 0, in_quote = 0;

            for (int i = p; i <= le; i = (i < le) ? next_cp(i) : le + 1) {
                if (i == s_cursor && editor_focus) ui_fill(w, x, y, 2, 16, UI_ACCENT);
                if (i == le) break;
                if (s_src[i] == '"' && !in_comment) in_quote = !in_quote;
                if (s_src[i] == ';' && !in_quote) in_comment = 1;

                uint32_t cc = in_comment ? COL_COMMENT : (in_quote || s_src[i] == '"') ? COL_STR : lcol;
                if (x + UI_MONO_W < edit_w - 4) {
                    char ch[5];
                    int n = next_cp(i) - i;
                    for (int k = 0; k < n && k < 4; k++) ch[k] = s_src[i + k];
                    ch[n < 4 ? n : 4] = '\0';
                    ui_text_mono(w, x, y, ch, cc);
                }
                x += UI_MONO_W;
            }
            p = le + 1;
        }

        // === 5. ПРАВАЯ ПАНЕЛЬ: ЖИВОЙ HEX-ПРЕДПРОСМОТР МАШИННОГО КОДА ===
        ui_fill(w, edit_w, EDIT_Y, PREVIEW_W, edit_h, UI_BG);
        ui_fill(w, edit_w, EDIT_Y, 1, edit_h, UI_BORDER);
        ui_text(w, edit_w + 10, EDIT_Y + 6, "Машинный код (x86-64)", UI_ACCENT);
        ui_hline(w, edit_w + 1, EDIT_Y + 26, PREVIEW_W - 1, COL_SEP);

        int max_hex_rows = (edit_h - 32) / LINE_H;
        for (int r = 0; r < max_hex_rows; r++) {
            int off = r * 8;
            if (off >= s_code_len) break;
            int y = EDIT_Y + 32 + r * LINE_H;
            char os[6];
            fmt_hex16((uint16_t)off, os);
            ui_text_mono(w, edit_w + 8, y, os, UI_TEXT_MUTED);
            for (int c = 0; c < 8 && off + c < s_code_len; c++) {
                char hs[3];
                fmt_hex8(s_code[off + c], hs);
                ui_text_mono(w, edit_w + 48 + c * 22, y, hs, UI_TEXT);
            }
        }

        // === 6. КОНСОЛЬ СБОРКИ (LOG) ===
        int ly = wh - STATUS_H - LOG_H;
        ui_fill(w, 0, ly, ww, LOG_H, 0x16191C);
        ui_hline(w, 0, ly, ww, UI_BORDER);
        ui_text(w, 10, ly + 8,  s_log1, s_log_err ? UI_DANGER : COL_LABEL);
        ui_text(w, 10, ly + 28, s_log2, UI_TEXT_MUTED);

        // === 7. СТАТУС-БАР ===
        int sy = wh - STATUS_H;
        ui_fill(w, 0, sy, ww, STATUS_H, UI_PANEL);
        ui_hline(w, 0, sy, ww, UI_BORDER);
        ui_label_muted(w, 10, sy + 4, "Ctrl+B — собрать | Ctrl+S — сохранить .asm | Base: 0x4000000000");

        char pos_s[32], n1[12], n2[12];
        ui_itoa(cur_line + 1, n1);
        ui_itoa(col_of(s_cursor) + 1, n2);
        int q = 0; pos_s[0] = '\0';
        q = str_app(pos_s, q, sizeof(pos_s), s_modified ? "* " : "");
        q = str_app(pos_s, q, sizeof(pos_s), "Стр ");
        q = str_app(pos_s, q, sizeof(pos_s), n1);
        q = str_app(pos_s, q, sizeof(pos_s), ", стб ");
        str_app(pos_s, q, sizeof(pos_s), n2);
        ui_text(w, ww - 10 - ui_text_width(pos_s), sy + 4, pos_s, UI_TEXT);

        ui_end(w);
    }

    ui_close(w);
    ov_exit(0);
    return 0;
}
