

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define LOG_MOD_ENABLE 1
#define LOG_MOD_NAME   "VMM"
#include <log.h>

#include <mem.h>
#include <utils.h>
#include <interrupts.h>
#include <mm/kmm.h>
#include <mm/vmm.h>

#define PF_ERR_PRESENT   (1U << 0) // page fault because page already present (protection)
#define PF_ERR_WRITE     (1U << 1)
#define PF_ERR_USER      (1U << 2)
#define PF_ERR_RESERVED  (1U << 3)
#define PF_ERR_IFETCH    (1U << 4)

static pagedir_t* g_kernel_dir        = NULL; // canonical kernel page directory (shared mappings)
static pagedir_t* g_current_dir       = NULL; // whichever page directory the CPU is running
static uintptr_t  g_kernel_dir_phys   = 0;    // physical address form of g_kernel_dir
static uintptr_t  g_current_dir_phys  = 0;    // physical address currently in CR3
static bool       g_vmm_initialized   = false; // set after first-time paging setup runs
static uint32_t   g_map_log_budget    = 8;     // keeps boot logs concise by limiting map spam

/* Flush exactly one virtual address from the TLB. */
static inline void vmm_invlpg(void* addr)
{
    // `invlpg` flushes TLB entry for `addr`; needed after mapping/unmapping a page.
    asm volatile("invlpg (%0)" :: "r"(addr) : "memory");
}

/* Read the CPU register that stores the address of the faulting page. */
static inline uintptr_t vmm_read_cr2(void)
{
    // CR2 stores the faulting linear address after a page fault.
    uintptr_t value;
    asm volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

/* Write a new page-directory physical address into CR3. */
static inline void vmm_write_cr3(uintptr_t phys)
{
    // CR3 must point to an aligned page directory frame.
    asm volatile("mov %0, %%cr3" :: "r"(phys) : "memory");
}

/* Convert PTE flag bits into the corresponding PDE flag bits. */
static inline uint32_t pte_to_pde_flags(uint32_t flags)
{
    uint32_t pde_flags = PDE_PRESENT;

    if (flags & PTE_WRITABLE) {
        pde_flags |= PDE_WRITABLE;
    }
    if (flags & PTE_USER) {
        pde_flags |= PDE_USER;
    }
    if (flags & PTE_WRITETHROUGH) {
        pde_flags |= PDE_WRITETHROUGH;
    }
    if (flags & PTE_CACHEDISABLE) {
        pde_flags |= PDE_CACHEDISABLE;
    }
    if (flags & PTE_GLOBAL) {
        pde_flags |= PDE_GLOBAL;
    }

    return pde_flags;
}

/* Remove any flag bits we do not explicitly support. */
static inline uint32_t sanitise_pte_flags(uint32_t flags)
{
    // Mask off unsupported bits so we never set CPU-defined reserved bits.
    return flags &
           (PTE_PRESENT | PTE_WRITABLE | PTE_USER | PTE_WRITETHROUGH |
            PTE_CACHEDISABLE | PTE_ACCESSED | PTE_DIRTY | PTE_PAT |
            PTE_GLOBAL | PTE_LV4_GLOBAL);
}

/* Obtain a virtual pointer to a page table via the physmap alias. */
static pagetable_t* vmm_get_table(pde_t pde)
{
    uintptr_t phys = PDE_PTABLE_ADDR(pde);
    if (phys == 0) {
        return NULL;
    }
    return (pagetable_t*)PHYS_TO_VIRT(phys); // physmap lets us dereference using virtual pointer
}

/* Forward declaration for the helper that ensures a page table exists. */
static pagetable_t* vmm_ensure_pt(pagedir_t* pdir, void* va, uint32_t flags, bool create); // see implementation near middle of file

/* Look up the PTE for a virtual address and optionally create the PT. */
static pte_t* vmm_lookup_pte(pagedir_t* pdir, uintptr_t virt,
                             bool create, uint32_t flags)
{
    if (!pdir) {
        return NULL;
    }

    uint32_t sanitized = sanitise_pte_flags(flags);
    pagetable_t* table = vmm_ensure_pt(pdir, (void*)virt, sanitized, create);
    if (!table) {
        return NULL;
    }

    return &table->table[VMM_TABLE_INDEX(virt)];
}

/* Check whether every entry inside a page table is currently unused. */
static bool pagetable_is_empty(pagetable_t* table)
{
    if (!table) {
        return true;
    }

    for (uint32_t i = 0; i < VMM_PAGES_PER_TABLE; ++i) {
        // scan over 1024 entries; acceptable because we do this after frees.
        if (PTE_IS_PRESENT(table->table[i])) {
            return false;
        }
    }
    return true;
}

/* Release every frame referenced by the table, then free the table itself. */
static void vmm_free_pagetable_deep(pagetable_t* table)
{
    if (!table) {
        return;
    }

    for (uint32_t i = 0; i < VMM_PAGES_PER_TABLE; ++i) {
        pte_t entry = table->table[i];
        if (PTE_IS_PRESENT(entry)) {
            void* phys = (void*)PTE_FRAME_ADDR(entry);
            if (phys) {
                kmm_frame_free(phys);
            }
        }
    }

    kmm_frame_free((void*)VIRT_TO_PHYS(table)); // final free releases the page table frame itself
}

pagedir_t* vmm_get_kerneldir(void)
{
    // Safe getter for other subsystems (heap etc.).
    return g_kernel_dir;
}

pagedir_t* vmm_get_current_pagedir(void)
{
    // Used by clone logic; returns NULL until vmm_init runs.
    return g_current_dir;
}

/* Create a new empty page directory and copy the kernel mappings. */
pagedir_t* vmm_create_address_space(void)
{
    void* pd_phys = kmm_frame_alloc();
    if (!pd_phys) {
        LOG_ERROR("Failed to allocate page directory frame\n");
        return NULL;
    }

    memset(PHYS_TO_VIRT(pd_phys), 0, VMM_PAGE_SIZE);
    pagedir_t* pd = (pagedir_t*)PHYS_TO_VIRT(pd_phys);

    if (g_kernel_dir) {
        // Copy kernel (supervisor) mappings so new spaces can still call into kernel code.
        for (uint32_t i = 0; i < VMM_PAGES_PER_DIR; ++i) {
            pde_t entry = g_kernel_dir->table[i];
            if (PDE_IS_PRESENT(entry) && !(entry & PDE_USER)) {
                pd->table[i] = entry;
            }
        }
    }

    return pd;
}

/* Switch the processor to a different page directory. */
bool vmm_switch_pagedir(pagedir_t* new_pd)
{
    if (!new_pd) {
        return false;
    }

    uintptr_t phys = (uintptr_t)VIRT_TO_PHYS(new_pd);
    if (!IS_ALIGNED(phys, VMM_PAGE_SIZE)) {
        LOG_ERROR("Attempt to switch to non-aligned page directory phys=0x%08x\n",
                  (uint32_t)phys);
        return false;
    }

    vmm_write_cr3(phys);
    g_current_dir_phys = phys;

    g_current_dir = new_pd;
    return true;
}

/* Make sure there is a page table for the requested address, and return it. */
static pagetable_t* vmm_ensure_pt(pagedir_t* pdir, void* va, uint32_t flags, bool create)
{
    if (!pdir) {
        return NULL;
    }

    uintptr_t virt = (uintptr_t)va;
    uint32_t dir_idx = VMM_DIR_INDEX(virt);
    pde_t* pde = &pdir->table[dir_idx];

    if (PDE_IS_PRESENT(*pde)) {
        // Upgrade PDE permissions if caller now needs extra bits set.
        if (flags & PTE_WRITABLE) {
            *pde |= PDE_WRITABLE;
        }
        if (flags & PTE_USER) {
            *pde |= PDE_USER;
        }
        if (flags & PTE_WRITETHROUGH) {
            *pde |= PDE_WRITETHROUGH;
        }
        if (flags & PTE_CACHEDISABLE) {
            *pde |= PDE_CACHEDISABLE;
        }
        return (pagetable_t*)PHYS_TO_VIRT(VMM_FRAME_ONLY(*pde));
    }

    if (!create) {
        return NULL;
    }

    void* pt_phys = kmm_frame_alloc();
    if (!pt_phys) {
        LOG_ERROR("Failed to allocate page table for dir[%u]\n", dir_idx);
        return NULL;
    }

    memset(PHYS_TO_VIRT(pt_phys), 0, VMM_PAGE_SIZE);

    uint32_t sanitized = sanitise_pte_flags(flags | PTE_PRESENT | PTE_WRITABLE);
    uint32_t pde_flags = pte_to_pde_flags(sanitized);
    *pde = VMM_FRAME_ONLY((uintptr_t)pt_phys) | pde_flags; // PDE points at new PT with requested bits

    return (pagetable_t*)PHYS_TO_VIRT(VMM_FRAME_ONLY(*pde));
}

/* Public wrapper so callers can explicitly request a page table. */
void vmm_create_pt(pagedir_t* pdir, void* va, uint32_t flags)
{
    uint32_t sanitized = sanitise_pte_flags(flags);
    (void)vmm_ensure_pt(pdir, va, sanitized, true);
}

/* Map a virtual address to a specific physical frame with provided flags. */
void vmm_map_page(pagedir_t* pdir, void* va, void* pa, uint32_t flags)
{
    if (!pdir) {
        return;
    }
    if (!va) {
        return;
    }
    if (!pa) {
        return;
    }

    uintptr_t virt = (uintptr_t)va;
    uintptr_t phys = (uintptr_t)pa;

    if (!IS_ALIGNED(virt, VMM_PAGE_SIZE)) {
        LOG_ERROR("Unaligned mapping request VA=0x%08x PA=0x%08x\n",
                  (uint32_t)virt, (uint32_t)phys);
        return;
    }
    if (!IS_ALIGNED(phys, VMM_PAGE_SIZE)) {
        LOG_ERROR("Unaligned mapping request VA=0x%08x PA=0x%08x\n",
                  (uint32_t)virt, (uint32_t)phys);
        return;
    }

    uint32_t final_flags = sanitise_pte_flags(flags | PTE_PRESENT); // PRESENT must always be set on mapped pages
    pte_t* pte = vmm_lookup_pte(pdir, virt, true, final_flags);
    if (!pte) {
        LOG_ERROR("Failed to obtain PTE for VA=0x%08x\n", (uint32_t)virt);
        return;
    }

    const uint32_t frame = VMM_FRAME_ONLY(phys);

    if (PTE_IS_PRESENT(*pte)) {
        // WARNING: Remapping to a new frame leaks the old frame unless caller freed it.
        if (PTE_FRAME_ADDR(*pte) != frame) {
            LOG_ERROR("Remapping VA=0x%08x from phys=0x%08x to phys=0x%08x\n",
                      (uint32_t)virt, (uint32_t)PTE_FRAME_ADDR(*pte),
                      frame);
        }
    }

    *pte = frame | final_flags;
    vmm_invlpg((void*)virt); // force CPU to see the new mapping immediately

    if (g_map_log_budget) {
        LOG_DEBUG("Mapped VA=0x%08x -> PA=0x%08x flags=0x%03x\n",
                  (uint32_t)virt, frame, final_flags);
        g_map_log_budget--;
    }
}

/* Return the physical frame currently mapped to the supplied virtual address. */
void* vmm_get_phys_frame(pagedir_t* pdir, void* va)
{
    if (!pdir || !va) {
        return NULL;
    }

    uintptr_t virt = (uintptr_t)va;
    pte_t* pte = vmm_lookup_pte(pdir, virt, false, 0);
    if (!pte) {
        return NULL;
    }

    if (!PTE_IS_PRESENT(*pte)) {
        return NULL;
    }

    return (void*)PTE_FRAME_ADDR(*pte);
}

/* Allocate a frame for a PTE if it was previously empty. */
int32_t vmm_page_alloc(pte_t* pte, uint32_t flags)
{
    if (!pte) {
        return -1;
    }

    if (PTE_IS_PRESENT(*pte)) {
        // Caller wanted to tweak flags only; no need to allocate a frame again.
        if (flags) {
            *pte |= sanitise_pte_flags(flags);
        }
        return 0;
    }

    void* phys = kmm_frame_alloc();
    if (!phys) {
        return -1;
    }

    memset(PHYS_TO_VIRT(phys), 0, VMM_PAGE_SIZE);

    uint32_t final_flags = sanitise_pte_flags(flags | PTE_PRESENT);
    uint32_t frame = VMM_FRAME_ONLY((uintptr_t)phys);
    *pte = frame | final_flags;

    return 0;
}

/* Free the physical frame referenced by a PTE and clear the PRESENT bit. */
void vmm_page_free(pte_t* pte)
{
    if (!pte) {
        return;
    }

    pte_t entry = *pte;
    if (!PTE_IS_PRESENT(entry)) {
        return;
    }

    void* phys = (void*)PTE_FRAME_ADDR(entry);
    if (phys) {
        kmm_frame_free(phys);
    }

    uint32_t flags = sanitise_pte_flags(entry) & ~PTE_PRESENT;
    *pte = flags;
}

/* Allocate and map a continuous virtual region page by page. */
bool vmm_alloc_region(pagedir_t* pdir, void* base, size_t size, uint32_t flags)
{
    if (!pdir) {
        return false;
    }
    if (!base) {
        return false;
    }
    if (size == 0) {
        return false;
    }

    uintptr_t start = (uintptr_t)VMM_PAGE_ALIGN_DOWN(base);
    uintptr_t end   = (uintptr_t)VMM_PAGE_ALIGN_UP((uintptr_t)base + size);
    if (end <= start) {
        return false;
    }

    uint32_t entry_flags = sanitise_pte_flags(flags | PTE_PRESENT);

    uintptr_t cursor = start;
    while (cursor < end) {
        // Sequentially touch each page; this is O(n) in number of pages requested.
        pte_t* pte = vmm_lookup_pte(pdir, cursor, true, entry_flags);
        if (!pte) {
            break;
        }
        if (vmm_page_alloc(pte, entry_flags) < 0) {
            break;
        }
        cursor += VMM_PAGE_SIZE;
    }

    if (cursor < end) {
        if (cursor > start) {
            vmm_free_region(pdir, (void*)start, cursor - start);
        }
        return false;
    }

    return true;
}

/* Free a continuous virtual region and tear down empty page tables. */
bool vmm_free_region(pagedir_t* pdir, void* base, size_t size)
{
    if (!pdir) {
        return false;
    }
    if (!base) {
        return false;
    }
    if (size == 0) {
        return false;
    }

    uintptr_t start = (uintptr_t)VMM_PAGE_ALIGN_DOWN(base);
    uintptr_t end   = (uintptr_t)VMM_PAGE_ALIGN_UP((uintptr_t)base + size);
    if (end <= start) {
        return false;
    }

    for (uintptr_t va = start; va < end; va += VMM_PAGE_SIZE) {
        uint32_t dir_idx = VMM_DIR_INDEX(va);
        pde_t pde        = pdir->table[dir_idx];

        if (!PDE_IS_PRESENT(pde)) {
            continue;
        }

        pagetable_t* table = (pagetable_t*)PHYS_TO_VIRT(VMM_FRAME_ONLY(pde)); // convert PDE frame back via physmap
        if (!table) {
            continue;
        }

        pte_t* pte = &table->table[VMM_TABLE_INDEX(va)];
        if (PTE_IS_PRESENT(*pte)) {
            vmm_page_free(pte);
            vmm_invlpg((void*)va);
        }

        if (pagetable_is_empty(table)) {
            bool can_free_pt = (pdir != g_kernel_dir) || (pde & PDE_USER);
            if (can_free_pt) {
                void* pt_phys = (void*)VMM_FRAME_ONLY(pde);
                pdir->table[dir_idx] = 0;
                if (pt_phys) {
                    kmm_frame_free(pt_phys);
                }
            }
            // NOTE: Kernel PDEs without PDE_USER stay allocated forever to simplify sharing.
        }
    }

    return true;
}

/* Create a deep copy of a page table, allocating new frames for present pages. */
pagetable_t* vmm_clone_pagetable(pagetable_t* src)
{
    if (!src) {
        return NULL;
    }

    void* clone_phys = kmm_frame_alloc();
    if (!clone_phys) {
        return NULL;
    }

    pagetable_t* clone = (pagetable_t*)PHYS_TO_VIRT(clone_phys);
    memset(clone, 0, sizeof(pagetable_t));

    for (uint32_t i = 0; i < VMM_PAGES_PER_TABLE; ++i) {
        pte_t entry = src->table[i];
        if (!PTE_IS_PRESENT(entry)) {
            continue;
        }

        void* frame_phys = kmm_frame_alloc();
        if (!frame_phys) {
            vmm_free_pagetable_deep(clone);
            return NULL;
        }

        void* src_page = PHYS_TO_VIRT(PTE_FRAME_ADDR(entry)); // clone uses physmap to access both frames
        void* dst_page = PHYS_TO_VIRT(frame_phys);
        memcpy(dst_page, src_page, VMM_PAGE_SIZE);

        uint32_t flags = sanitise_pte_flags(entry);
        clone->table[i] = VMM_FRAME_ONLY((uintptr_t)frame_phys) | flags;
    }

    return clone;
}

/* Clone the current page directory, sharing kernel mappings and copying user ones. */
pagedir_t* vmm_clone_pagedir(void)
{
    pagedir_t* current = vmm_get_current_pagedir();
    if (!current) {
        return NULL;
    }

    pagedir_t* clone = vmm_create_address_space();
    if (!clone) {
        return NULL;
    }

    for (uint32_t i = 0; i < VMM_PAGES_PER_DIR; ++i) {
        pde_t src_pde = current->table[i];
        if (!PDE_IS_PRESENT(src_pde)) {
            continue;
        }

        if (src_pde & PDE_USER) {
            pagetable_t* src_table = vmm_get_table(src_pde);
            pagetable_t* cloned_table = vmm_clone_pagetable(src_table);
            if (!cloned_table) {
                // NOTE: Cleanup loop only frees what we already cloned; callers should handle NULL.
                for (uint32_t j = 0; j < i; ++j) {
                    pde_t dst_pde = clone->table[j];
                    if (!PDE_IS_PRESENT(dst_pde)) {
                        continue;
                    }
                    if (dst_pde & PDE_USER) {
                        pagetable_t* dst_table = vmm_get_table(dst_pde);
                        vmm_free_pagetable_deep(dst_table);
                    }
                }
                kmm_frame_free((void*)VIRT_TO_PHYS(clone));
                return NULL;
            }

            uintptr_t phys = (uintptr_t)VIRT_TO_PHYS(cloned_table);
            clone->table[i] = (VMM_FRAME_ONLY(phys)) |
                              (src_pde & ~PDE_FRAME_MASK);
        } else {
            clone->table[i] = src_pde; // kernel mappings shared between address spaces
        }
    }

    return clone;
}

/* Perform the one-time setup of paging, identity map, and physmap. */
void vmm_init(void)
{
    if (g_vmm_initialized) {
        LOG_DEBUG("vmm_init called multiple times\n");
        return;
    }

    register_interrupt_handler(14, _vmm_page_fault_handler);

    void* pd_phys = kmm_frame_alloc();
    if (!pd_phys) {
        LOG_ERROR("Failed to allocate kernel page directory frame\n");
        return;
    }

    uintptr_t old_pd_phys;
    asm volatile("mov %%cr3, %0" : "=r"(old_pd_phys)); // bootloader leaves a partially configured directory here
    pagedir_t* old_pd =
        (pagedir_t*)PHYS_TO_VIRT(VMM_FRAME_ONLY(old_pd_phys));

    memcpy(PHYS_TO_VIRT(pd_phys), old_pd, VMM_PAGE_SIZE);

    g_kernel_dir_phys  = VMM_FRAME_ONLY((uintptr_t)pd_phys);
    g_kernel_dir       = (pagedir_t*)PHYS_TO_VIRT(g_kernel_dir_phys);
    g_current_dir      = g_kernel_dir;
    g_current_dir_phys = g_kernel_dir_phys;

    /* Identity map the first megabyte so legacy hardware remains accessible. */
    for (uintptr_t phys = IDENTITY_MAP_START; phys < IDENTITY_MAP_END;
         phys += VMM_PAGE_SIZE) {
        vmm_map_page(g_kernel_dir, (void*)phys, (void*)phys, PTE_WRITABLE);
    }
    LOG_DEBUG("Identity mapped first 1MB of physical memory\n");

    uint32_t total_frames = kmm_get_total_frames();
    uint64_t total_bytes  = (uint64_t)total_frames * VMM_PAGE_SIZE;
    const uint64_t physmap_window_bytes =
        0x100000000ULL - (uint64_t)PHYSMAP_BASE;
    if (total_bytes > physmap_window_bytes) {
        LOG_P("Physmap covers %llu KB out of %llu KB of physical memory\n",
              (unsigned long long)(physmap_window_bytes / 1024ULL),
              (unsigned long long)(total_bytes / 1024ULL));
        total_bytes = physmap_window_bytes;
    }

    for (uint64_t offset = 0; offset < total_bytes; offset += VMM_PAGE_SIZE) {
        // Linear scan maps every frame: O(number of frames), runs only during boot.
        uintptr_t phys = (uintptr_t)offset;
        uintptr_t virt = (uintptr_t)PHYSMAP_BASE + offset;
        vmm_map_page(g_kernel_dir, (void*)virt, (void*)phys, PTE_WRITABLE);
    }
    uint32_t physmap_frames = (uint32_t)(total_bytes / VMM_PAGE_SIZE);
    LOG_DEBUG("Physmap established for %u frames (~%llu KB)\n",
              physmap_frames, (unsigned long long)(total_bytes / 1024ULL));

    if (!vmm_switch_pagedir(g_kernel_dir)) {
        LOG_ERROR("Failed to activate kernel page directory\n");
        return;
    }

    g_vmm_initialized = true;
}

/* Simple page-fault handler that logs what happened and returns. */
void _vmm_page_fault_handler(struct interrupt_context* ctx)
{
    uint32_t err = ctx ? ctx->error_code : 0;
    uintptr_t fault_addr = vmm_read_cr2();

    const char* present_str = (err & PF_ERR_PRESENT) ? "protection" : "not-present";
    const char* access_str  = (err & PF_ERR_WRITE) ? "write" : "read";
    const char* mode_str    = (err & PF_ERR_USER) ? "user" : "kernel";
    const char* reserved_str= (err & PF_ERR_RESERVED) ? "reserved-bit" : "no-resv";
    const char* fetch_str   = (err & PF_ERR_IFETCH) ? "ifetch" : "data";

    LOG_ERROR("Page fault @VA=0x%08x err=0x%08x [%s %s %s %s %s] EIP=0x%08x\n",
              (uint32_t)fault_addr, err,
              present_str, access_str, mode_str, reserved_str, fetch_str,
              ctx ? ctx->eip : 0);
}

// Cheat Sheet:
// Key concepts:
// - Page directories (PDE) point to page tables (PTEs) that map 4 KB pages.
// - Physmap: PHYS_TO_VIRT lets the kernel view any physical frame as virtual memory.
// - CR3 switch + invlpg keep the CPU's TLB in sync with software page tables.
// Common pitfalls:
// - Always align physical and virtual addresses to 4 KB before mapping.
// - Forgetting sanitise_pte_flags can set reserved bits and trigger faults.
// - Cloning PDEs must copy user mappings; kernel entries can be shared.
// How this works:
// - vmm_init clones the boot-time directory, then identity-maps low memory.
// - It establishes a physmap so KMM and friends can edit frames via virtual pointers.
// - Mapping helpers ensure page tables exist, set PTE bits, and flush TLB entries.
// - Region alloc/free walk pages sequentially, allocating or freeing frames and PTs.
