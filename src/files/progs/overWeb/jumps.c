__attribute__((naked)) int setjmp(void* env) {
    __asm__ volatile (
        "mov %%rbx, 0x00(%%rdi)\n"
        "mov %%rbp, 0x08(%%rdi)\n"
        "mov %%r12, 0x10(%%rdi)\n"
        "mov %%r13, 0x18(%%rdi)\n"
        "mov %%r14, 0x20(%%rdi)\n"
        "mov %%r15, 0x28(%%rdi)\n"
        "lea 8(%%rsp), %%rdx\n" // Сохраняем RSP до вызова функции
        "mov %%rdx, 0x30(%%rdi)\n"
        "mov (%%rsp), %%rdx\n"  // Сохраняем адрес возврата (RIP)
        "mov %%rdx, 0x38(%%rdi)\n"
        "xor %%eax, %%eax\n"    // Возвращаем 0 при первом вызове
        "ret\n"
        ::: "memory"
    );
}

__attribute__((naked)) void longjmp(void* env, int val) {
    __asm__ volatile (
        "mov %%esi, %%eax\n"
        "test %%eax, %%eax\n"
        "jnz 1f\n"
        "inc %%eax\n"           // longjmp не может вернуть 0
        "1:\n"
        "mov 0x00(%%rdi), %%rbx\n"
        "mov 0x08(%%rdi), %%rbp\n"
        "mov 0x10(%%rdi), %%r12\n"
        "mov 0x18(%%rdi), %%r13\n"
        "mov 0x20(%%rdi), %%r14\n"
        "mov 0x28(%%rdi), %%r15\n"
        "mov 0x30(%%rdi), %%rsp\n"
        "mov 0x38(%%rdi), %%rdx\n"
        "jmp *%%rdx\n"          // Прыжок по сохраненному RIP
        ::: "memory"
    );
}

int _setjmp(void*) __attribute__((alias("setjmp")));

extern double pow(double,double);
double cbrt(double x) {return x<0 ? -pow(-x,1.0/3) : pow(x,1.0/3);}
