[BITS 32]

; ================================================================
; syscall.asm — железо перехода Ring 3 <-> Ring 0:
;   * своя GDT: kernel code/data (DPL=0), user code/data (DPL=3), TSS;
;   * TSS: по прерыванию из Ring 3 процессор берёт стек Ring 0 из
;     TSS.ESP0/SS0 — без TSS int из Ring 3 не переключил бы стек;
;   * IDT: вектор 0x80 — interrupt gate с DPL=3 (только такой gate
;     Ring 3 вправе дёрнуть через `int`), остальные векторы пустые;
;   * обработчик int 0x80: сохраняет регистры Ring 3, зовёт
;     syscall_dispatch() (C, Ring 0), результат — в сохранённый EAX,
;     `iret` возвращает управление Ring 3 после `int 0x80`;
;   * enter_usermode(): строит кадр iret (SS/ESP/EFLAGS/CS/EIP)
;     и "возвращается" сразу в Ring 3.
; ================================================================

KERNEL_CS equ 0x08
KERNEL_DS equ 0x10
USER_CS   equ 0x1B              ; 0x18 | RPL3
USER_DS   equ 0x23              ; 0x20 | RPL3
TSS_SEL   equ 0x28
SYS_KEXIT equ 0

RING0_STACK_TOP equ 0x8F000     ; внутри зарезервированного под стек
                                ; диапазона 0x80000..0x90000 (см. pmm)

global syscall_cpu_init
global enter_usermode
global exec_jump
global spawn_exec
extern kexecve
global idt_set_gate
global page_fault_entry
global tss_set_esp0
global syscall_main_esp0
global syscall_enable_user_preemption
extern syscall_dispatch
extern page_fault_note
extern page_fault_panic
extern sched_handle_user_fault
extern sched_handle_sys_exit

USER_EXIT_PF equ 240            ; enter_usermode: Ring 3 убит по #PF
                                ; (USER_EXIT_PAGEFAULT в syscall.h)

section .text

; ---------------------------------------------------------------
; syscall_cpu_init(void)
; ---------------------------------------------------------------
syscall_cpu_init:
    mov dword [spawn_active], 0
    mov dword [user_return_eflags], 0x002
    ; --- TSS: обнулить, ESP0/SS0 = стек Ring 0 ---
    mov edi, tss
    mov ecx, 26                 ; 104 байта
    xor eax, eax
    rep stosd
    mov dword [tss + 4], RING0_STACK_TOP    ; ESP0
    mov dword [tss + 8], KERNEL_DS          ; SS0
    mov dword [tss + 100], 104              ; I/O bitmap offset = за TSS

    ; --- дескриптор TSS в GDT (база = адрес tss) ---
    mov eax, tss
    mov word [gdt_tss + 0], 103             ; лимит
    mov word [gdt_tss + 2], ax
    shr eax, 16
    mov byte [gdt_tss + 4], al
    mov byte [gdt_tss + 5], 0x89            ; present, DPL=0, TSS(386) available
    mov byte [gdt_tss + 6], 0
    mov byte [gdt_tss + 7], ah

    ; --- IDT: обнулить, вектор 0x80 -> syscall_entry, gate DPL=3 ---
    mov edi, idt
    mov ecx, 256 * 2                        ; 256 записей по 8 байт
    xor eax, eax
    rep stosd

    mov eax, syscall_entry
    mov word [idt + 0x80 * 8 + 0], ax
    mov word [idt + 0x80 * 8 + 2], KERNEL_CS
    mov byte [idt + 0x80 * 8 + 4], 0
    mov byte [idt + 0x80 * 8 + 5], 0xEE     ; present, DPL=3, 32-bit int gate
    shr eax, 16
    mov word [idt + 0x80 * 8 + 6], ax

    lgdt [gdt_descriptor]
    jmp KERNEL_CS:.reload_cs
.reload_cs:
    mov ax, KERNEL_DS
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    mov ax, TSS_SEL
    ltr ax
    lidt [idt_descriptor]
    ret

; ---------------------------------------------------------------
; void idt_set_gate(uint8_t vec, uint32_t handler, uint8_t type_attr)
; Поставить gate в уже загруженную IDT (paging_init ставит так #PF).
; ---------------------------------------------------------------
idt_set_gate:
    mov eax, [esp + 4]              ; vec
    mov ecx, [esp + 8]              ; handler
    mov edx, [esp + 12]             ; type_attr
    lea eax, [idt + eax * 8]
    mov word [eax + 0], cx
    mov word [eax + 2], KERNEL_CS
    mov byte [eax + 4], 0
    mov byte [eax + 5], dl
    shr ecx, 16
    mov word [eax + 6], cx
    ret

; Update the TSS ring-0 stack used for the next CPL3 interrupt.
tss_set_esp0:
    mov eax, [esp + 4]
    mov [tss + 4], eax
    ret

; Main user context can be a synchronous kspawn child on spawn_stack.
syscall_main_esp0:
    cmp dword [spawn_active], 0
    jne .spawn_stack
    mov eax, RING0_STACK_TOP
    ret
.spawn_stack:
    mov eax, spawn_stack_top
    ret

; Enable IF in the EFLAGS image used by future user-mode iret frames.
syscall_enable_user_preemption:
    mov dword [user_return_eflags], 0x202
    ret

; ---------------------------------------------------------------
; обработчик int 0x80. Сюда попадаем уже в Ring 0, на стеке
; (от TSS.ESP0) лежат SS/ESP/EFLAGS/CS/EIP пользователя.
; EAX = номер, EBX..EDI = аргументы (см. syscall.h).
; ---------------------------------------------------------------
syscall_entry:
    cmp eax, SYS_KEXIT
    je .exit

    ; СНАЧАЛА pushad: номер syscall'а лежит в EAX, а загрузка
    ; сегментов ниже делается через AX и номер бы затёрла.
    pushad                      ; слоты от ESP: EDI,ESI,EBP,ESP,EBX,EDX,ECX,EAX
    push ds
    push es
    push fs
    push gs
    mov ax, KERNEL_DS
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax

    ; Аргументы dispatch'а берём из слотов pushad (от текущего ESP:
    ; EDI=+16, ESI=+20, EBX=+32, EDX=+36, ECX=+40, EAX=+44; каждый
    ; push сдвигает следующие смещения на 4).
    ; syscall_dispatch(nr=EAX, a1=EBX, a2=ECX, a3=EDX, a4=ESI, a5=EDI)
    push dword [esp + 16]       ; a5 = EDI
    push dword [esp + 24]       ; a4 = ESI
    push dword [esp + 44]       ; a3 = EDX
    push dword [esp + 52]       ; a2 = ECX
    push dword [esp + 48]       ; a1 = EBX
    push dword [esp + 64]       ; nr = EAX
    call syscall_dispatch
    add esp, 24

    mov [esp + 44], eax         ; результат -> сохранённый EAX pushad'а

    pop gs
    pop fs
    pop es
    pop ds
    popad
    iret                        ; Ring 3, инструкция после int 0x80

.exit:
    ; Before the PIT scheduler is enabled, retain the original process exit.
    cmp dword [user_return_eflags], 0x202
    jne .legacy_exit
    ; A scheduler-owned user thread exits only itself; the process leader
    ; retains the original SYS_KEXIT return path into kmain. Align this
    ; interrupt stack for the i386 SysV C ABI before calling C.
    and esp, 0xFFFFFFF0
    sub esp, 12
    push ebx
    call sched_handle_sys_exit
    add esp, 4
.legacy_exit:
    mov eax, ebx                ; process exit code for the main user context
    mov [user_exit_code], eax
    jmp resume_kernel

; ---------------------------------------------------------------
; #PF (вектор 14, ставит paging_init через idt_set_gate).
; Кадр в обоих случаях: [ESP]=err, [ESP+4]=EIP, [ESP+8]=CS.
;   CS&3 == 3 — провинился Ring 3: фиксируем фолт и убиваем его
;     тем же путём, что SYS_KEXIT, но с кодом USER_EXIT_PF;
;   иначе фолт в самом ядре — page_fault_panic() (не возвращается).
; ---------------------------------------------------------------
page_fault_entry:
    test dword [esp + 8], 3
    jnz .user_fault

    pushad
    push ds
    push es
    push fs
    push gs
    mov ax, KERNEL_DS
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov eax, cr2
    ; page_fault_panic(cr2, err, eip): err/eip — слоты кадра за
    ; pushad (32 Б) и сегментами (16 Б): err=+48, eip=+52, каждый
    ; следующий push сдвигает адрес err ещё на 4.
    push dword [esp + 52]       ; eip
    push dword [esp + 52]       ; err (сдвинулся первым push'ем)
    push eax                    ; cr2
    call page_fault_panic
.hang:
    hlt
    jmp .hang

.user_fault:
    pushad
    push ds
    push es
    push fs
    push gs
    mov ax, KERNEL_DS
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov eax, cr2
    push dword [esp + 52]       ; eip
    push dword [esp + 52]       ; err
    push eax                    ; cr2
    call page_fault_note        ; записать адрес/ошибку для отчёта
    add esp, 12
    cmp dword [user_return_eflags], 0x202
    jne .legacy_user_fault
    and esp, 0xFFFFFFF0        ; align the interrupt stack for the C ABI
    call sched_handle_user_fault ; scheduler threads die independently
.legacy_user_fault:
    mov dword [user_exit_code], USER_EXIT_PF
    ; fallthrough в общий возврат в ядро

resume_kernel:
    cmp dword [spawn_active], 0
    jne spawn_resume
    mov esp, [saved_kernel_esp]
    mov ax, KERNEL_DS
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    pop ebx                     ; callee-saved, сохранённые enter_usermode
    pop esi
    pop edi
    pop ebp
    mov eax, [user_exit_code]
    ret

 ; Run the child on a separate ring-0 interrupt stack, keeping the
 ; parent's syscall frame and C call stack intact. Nested spawn is rejected
 ; by kspawn, but execve chains inside the child remain supported.
spawn_exec:
    push ebp
    push edi
    push esi
    push ebx
    mov [spawn_kernel_esp], esp
    mov dword [spawn_active], 1
    mov dword [tss + 4], spawn_stack_top
    push dword 0                 ; envp
    push dword [esp + 28]        ; argv (4 saved regs + envp)
    push dword [esp + 28]        ; path (plus two pushed args)
    call kexecve                 ; returns only on loader error
    add esp, 12
    jmp spawn_finish

spawn_resume:
    mov esp, [spawn_kernel_esp]
    mov ax, KERNEL_DS
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov eax, [user_exit_code]
    and eax, 255
spawn_finish:
    mov dword [spawn_active], 0
    mov dword [tss + 4], RING0_STACK_TOP
    pop ebx
    pop esi
    pop edi
    pop ebp
    ret

; ---------------------------------------------------------------
; void exec_jump(uint32_t entry, uint32_t user_esp) — не возвращается.
;
; Вызывается из kexecve() уже в Ring 0 (мы внутри обработчика
; int 0x80, на стеке Ring 0). Старый кадр syscall'а просто бросаем:
; образ Ring 3 заменён, возвращаться в него некуда. Строим такой же
; кадр iret, как enter_usermode, но сегменты данных сразу ставим
; пользовательские: у загруженного ELF нет кода, который бы их
; перезагрузил, а лежать в регистрах после iret останутся именно они.
; saved_kernel_esp от enter_usermode не трогаем — по SYS_KEXIT из
; нового образа управление вернётся в kmain, как обычно.
; ---------------------------------------------------------------
exec_jump:
    mov eax, [esp + 4]              ; entry
    mov ecx, [esp + 8]              ; user_esp (argc/argv/envp уже там)

    mov dx, USER_DS
    mov ds, dx
    mov es, dx
    mov fs, dx
    mov gs, dx

    push USER_DS                    ; SS
    push ecx                        ; ESP (стек новой программы)
    push dword [user_return_eflags] ; EFLAGS: IF according to PIT state
    push USER_CS                    ; CS
    push eax                        ; EIP = e_entry
    iret                            ; Ring 3, новый образ

; ---------------------------------------------------------------
; int enter_usermode(void (*entry)(void), void *user_stack_top)
; ---------------------------------------------------------------
enter_usermode:
    ; Callee-saved регистры kmain обязаны пережить вояж в Ring 3,
    ; а SYS_KEXIT минует эпилог юзерского кода — сохраняем сами.
    push ebp
    push edi
    push esi
    push ebx
    mov [saved_kernel_esp], esp
    mov eax, [esp + 20]             ; entry (после 4 push'ей)
    mov ecx, [esp + 24]             ; user_stack_top

    push USER_DS                    ; SS
    push ecx                        ; ESP (стек Ring 3)
    push dword [user_return_eflags] ; IF enabled after PIT scheduler start
    push USER_CS                    ; CS
    push eax                        ; EIP
    iret                            ; CPL 3, увидимся на SYS_KEXIT

section .data
align 8
gdt_start:
    dq 0                                        ; null
    dq 0x00CF9A000000FFFF                       ; kernel code, DPL=0
    dq 0x00CF92000000FFFF                       ; kernel data, DPL=0
    dq 0x00CFFA000000FFFF                       ; user code,   DPL=3
    dq 0x00CFF2000000FFFF                       ; user data,   DPL=3
gdt_tss:
    dq 0                                        ; TSS, заполняется в init
gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1
    dd gdt_start

idt_descriptor:
    dw 256 * 8 - 1
    dd idt
user_return_eflags:
    dd 0x002

section .bss
align 8
tss:                 resb 104
idt:                 resb 256 * 8
saved_kernel_esp:    resd 1
user_exit_code:      resd 1
spawn_active:        resd 1
spawn_kernel_esp:    resd 1
alignb 16
spawn_stack:         resb 16384
spawn_stack_top:

section .note.GNU-stack noalloc noexec nowrite progbits
