[BITS 32]

KERNEL_DS equ 0x10

extern sched_timer_dispatch
extern sched_resched_dispatch
extern sched_run_thread

global scheduler_irq_entry
global scheduler_resched_entry
global scheduler_task_bootstrap
global scheduler_idle_bootstrap

; Interrupt stack frame saved by hardware, followed by this register frame:
; gs,fs,es,ds,edi,esi,ebp,esp,ebx,edx,ecx,eax,eip,cs,eflags.
; The C scheduler returns the stack pointer of the next runnable thread.
scheduler_irq_entry:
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

    ; Acknowledge IRQ0 before allowing a context switch.
    mov al, 0x20
    out 0x20, al

    mov eax, esp
    and esp, 0xFFFFFFF0
    sub esp, 12
    push eax
    call sched_timer_dispatch
    add esp, 4
    mov esp, eax
    jmp scheduler_restore

; Kernel voluntary reschedule / thread exit. No PIC EOI is due for int 0x81.
scheduler_resched_entry:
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

    mov eax, esp
    and esp, 0xFFFFFFF0
    sub esp, 12
    push eax
    call sched_resched_dispatch
    add esp, 4
    mov esp, eax

scheduler_restore:
    pop gs
    pop fs
    pop es
    pop ds
    popad
    iretd

; New thread frames seed EBX with the thread pointer. Enter C with a clean
; 16-byte call-site alignment; sched_run_thread never returns normally.
scheduler_task_bootstrap:
    sub esp, 12
    push ebx
    call sched_run_thread
    add esp, 16
.hang:
    cli
    hlt
    jmp .hang

scheduler_idle_bootstrap:
    sti
.idle:
    hlt
    jmp .idle

section .note.GNU-stack noalloc noexec nowrite progbits
