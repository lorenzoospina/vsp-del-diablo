// SPDX-License-Identifier: GPL-2.0
/* T618 (WINSOC): piezas de runtime que MSVC trae y clang/lld no.
 *  - __security_push_cookie / __security_pop_cookie (displib.lib las llama): sin proteccion extra, solo ret
 *    (no tocan registros ni pila, se llaman con la pila ya armada).
 *  - _InterlockedAdd64: intrinseco de MSVC; aqui con el builtin atomico. */
__asm__(".globl __security_push_cookie\n__security_push_cookie:\n ret\n"
        ".globl __security_pop_cookie\n__security_pop_cookie:\n ret\n");
long long _InterlockedAdd64(long long volatile *p, long long v)
{
    return __atomic_add_fetch(p, v, __ATOMIC_SEQ_CST);
}
