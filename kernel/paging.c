#include <stdint.h>
#include <stddef.h>
#include "kernel/paging.h"
#include "hal/pmm.h"
#include "hal/video.h"
#include "hal/serial.h"

#define PTE_PRESENT  0x001u
#define PTE_RW       0x002u
#define PTE_USER     0x004u

#define PAGE_MASK    0xFFFFF000u

/* Каталог обязан быть выровнен на 4096 (это адрес для CR3), но
 * SUBALIGN(4) у .bss в linker.ld выравнивание переменной ломает —
 * поэтому каталог выделяем с запасом и ровняем адрес руками. */
static uint32_t pd_storage[1024 + 1024];
static uint32_t *page_directory;
static uint32_t *kernel_page_directory;
static int paging_on;

static uint32_t fault_addr, fault_err;
static int fault_count;

uint32_t paging_last_fault_addr(void) { return fault_addr; }
uint32_t paging_last_fault_err(void)  { return fault_err; }
int paging_fault_count(void)          { return fault_count; }

extern void idt_set_gate(uint8_t vec, uint32_t handler, uint8_t type_attr);
extern void page_fault_entry(void);

static void invlpg(uint32_t vaddr)
{
    if (paging_on)
        __asm__ volatile ("invlpg (%0)" :: "r"(vaddr) : "memory");
}

static uint32_t *table_for_directory(uint32_t *directory, uint32_t vaddr,
                                     int create)
{
    uint32_t pdi = vaddr >> 22;
    if ((directory[pdi] & PTE_PRESENT) == 0) {
        if (!create)
            return NULL;
        uint32_t *tbl = pmm_alloc();
        if (tbl == NULL)
            return NULL;
        for (int i = 0; i < 1024; i++)
            tbl[i] = 0;
        directory[pdi] = (uint32_t)(uintptr_t)tbl |
                         PTE_PRESENT | PTE_RW | PTE_USER;
    }
    return (uint32_t *)(uintptr_t)(directory[pdi] & PAGE_MASK);
}

static uint32_t *table_for(uint32_t vaddr, int create)
{
    return table_for_directory(page_directory, vaddr, create);
}

void paging_map_in(uint32_t *directory, uint32_t vaddr, uint32_t paddr,
                   uint32_t size, int user, int writable)
{
    if (directory == NULL || size == 0 ||
        (uint64_t)vaddr + size > 0x100000000ull ||
        (uint64_t)paddr + size > 0x100000000ull)
        return;

    uint32_t first_va = vaddr & PAGE_MASK;
    uint32_t first_pa = paddr & PAGE_MASK;
    uint32_t last_va = (uint32_t)(((uint64_t)vaddr + size - 1) & PAGE_MASK);
    for (uint32_t va = first_va, pa = first_pa;; va += PAGE_SIZE, pa += PAGE_SIZE) {
        uint32_t *tbl = table_for_directory(directory, va, 1);
        if (tbl != NULL) {
            uint32_t pdi = va >> 22;
            directory[pdi] |= PTE_PRESENT | PTE_RW;
            if (user)
                directory[pdi] |= PTE_USER;
            tbl[(va >> 12) & 0x3FF] = (pa & PAGE_MASK) | PTE_PRESENT |
                (writable ? PTE_RW : 0) | (user ? PTE_USER : 0);
            if (directory == page_directory)
                invlpg(va);
        }
        if (va == last_va)
            break;
    }
}

void paging_map(uint32_t vaddr, uint32_t size, int user, int writable)
{
    paging_map_in(page_directory, vaddr, vaddr, size, user, writable);
}

uint32_t *paging_current_directory(void)
{
    return page_directory;
}

uint32_t *paging_directory_create_user(void)
{
    if (page_directory == NULL)
        return NULL;

    uint32_t *directory = pmm_alloc();
    if (directory == NULL)
        return NULL;
    for (uint32_t i = 0; i < 1024; i++)
        directory[i] = 0;

    for (uint32_t pdi = 0; pdi < 1024; pdi++) {
        uint32_t source_pde = page_directory[pdi];
        if ((source_pde & PTE_PRESENT) == 0)
            continue;
        uint32_t *source = (uint32_t *)(uintptr_t)(source_pde & PAGE_MASK);
        uint32_t *copy = pmm_alloc();
        if (copy == NULL) {
            paging_directory_destroy(directory);
            return NULL;
        }
        for (uint32_t i = 0; i < 1024; i++)
            copy[i] = source[i] & ~PTE_USER;
        directory[pdi] = (uint32_t)(uintptr_t)copy |
                         (source_pde & 0xFFFu) | PTE_PRESENT | PTE_RW | PTE_USER;
    }

    /* Only share immutable user-mode trampoline code. Per-process ELF data
     * and writable user BSS must never be inherited from the parent. */
    extern uint8_t user_text_start[];
    extern uint8_t user_text_end[];
    uint32_t start = (uint32_t)(uintptr_t)user_text_start;
    uint32_t end = (uint32_t)(uintptr_t)user_text_end;
    if (end > start)
        paging_map_in(directory, start, start, end - start, 1, 0);
    return directory;
}

void paging_directory_destroy(uint32_t *directory)
{
    if (directory == NULL || directory == kernel_page_directory ||
        directory == page_directory)
        return;
    for (uint32_t pdi = 0; pdi < 1024; pdi++) {
        if (directory[pdi] & PTE_PRESENT)
            pmm_free((void *)(uintptr_t)(directory[pdi] & PAGE_MASK));
    }
    pmm_free(directory);
}

void paging_switch_directory(uint32_t *directory)
{
    if (directory == NULL || directory == page_directory)
        return;
    page_directory = directory;
    __asm__ volatile ("mov %0, %%cr3" :: "r"((uint32_t)(uintptr_t)directory)
                      : "memory");
}

int paging_user_range(uint32_t addr, uint32_t size, int write)
{
    if (size == 0)
        return 1;
    if (!paging_on || page_directory == NULL)
        return 0;

    uint64_t end = (uint64_t)addr + size;
    if (addr == 0 || end > 0x100000000ull || end <= addr)
        return 0;

    uint32_t page = addr & PAGE_MASK;
    uint32_t last = (uint32_t)((end - 1) & PAGE_MASK);
    for (;;) {
        uint32_t pdi = page >> 22;
        uint32_t pde = page_directory[pdi];
        uint32_t pde_need = PTE_PRESENT | PTE_USER |
                            (write ? PTE_RW : 0);
        if ((pde & pde_need) != pde_need)
            return 0;
        uint32_t *tbl = (uint32_t *)(uintptr_t)(pde & PAGE_MASK);
        uint32_t pte = tbl[(page >> 12) & 0x3FF];
        if ((pte & (PTE_PRESENT | PTE_USER)) !=
            (PTE_PRESENT | PTE_USER) || (write && !(pte & PTE_RW)))
            return 0;
        if (page == last)
            return 1;
        page += PAGE_SIZE;
    }
}

void paging_init(void)
{
    page_directory = (uint32_t *)(uintptr_t)
        (((uintptr_t)pd_storage + PAGE_SIZE - 1) & ~(uintptr_t)(PAGE_SIZE - 1));

    /* Каталог — в .bss, а полагаться на её обнуление нельзя:
     * чистим сами, прежде чем строить таблицы. */
    for (int i = 0; i < 1024; i++)
        page_directory[i] = 0;

    uint64_t mem_top64 = (uint64_t)pmm_total_pages() * PAGE_SIZE;
    uint32_t mem_top = (mem_top64 > 0xFFFFFFFFull)
                       ? 0xFFFFFFFFu : (uint32_t)mem_top64;

    /* Вся RAM — тождественно, Supervisor, RW. Пользовательские
     * куски поверх этого перепометят paging_map(..., user=1). */
    for (uint32_t va = 0; va < mem_top; va += PAGE_SIZE) {
        uint32_t *tbl = table_for(va, 1);
        if (tbl == NULL)
            break;
        tbl[(va >> 12) & 0x3FF] = va | PTE_PRESENT | PTE_RW;
        if (va == mem_top - PAGE_SIZE)
            break;
    }

    /* Видеобуфер живёт вне RAM (0xE0000000 у QEMU): отобразить. */
    uint32_t lfb = video_framebuffer();
    if (lfb != 0)
        paging_map(lfb, video_framebuffer_size(), 0, 1);

    idt_set_gate(14, (uint32_t)(uintptr_t)page_fault_entry, 0x8E);

    /* CR3 = каталог (физический == виртуальный, отображение
     * тождественное), CR0 |= PG|WP: WP заставляет и Ring 0 уважать
     * read-only страницы. */
    __asm__ volatile (
        "mov %0, %%cr3\n"
        "mov %%cr0, %%eax\n"
        "or $0x80010000, %%eax\n"
        "mov %%eax, %%cr0\n"
        :: "r"((uint32_t)(uintptr_t)page_directory) : "eax", "memory");
    paging_on = 1;
    kernel_page_directory = page_directory;
}

/* --- #PF: вызывается из asm-входа (kernel/syscall.asm) --- */

void page_fault_note(uint32_t cr2, uint32_t err, uint32_t eip)
{
    (void)eip;
    fault_addr = cr2;
    fault_err = err;
    fault_count++;
}

static void serial_hex(uint32_t v)
{
    static const char digits[] = "0123456789ABCDEF";
    char buf[11];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 8; i++)
        buf[2 + i] = digits[(v >> (28 - 4 * i)) & 0xF];
    buf[10] = '\0';
    serial_write(buf);
}

__attribute__((noreturn)) void page_fault_panic(uint32_t cr2, uint32_t err,
                                               uint32_t eip)
{
    serial_write("\n[BUG] kernel page fault at ");
    serial_hex(cr2);
    serial_write(" err=");
    serial_hex(err);
    serial_write(" eip=");
    serial_hex(eip);
    serial_write(" - halted\n");
    for (;;)
        __asm__ volatile ("cli; hlt");
}
