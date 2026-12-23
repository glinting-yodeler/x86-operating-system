
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define LOG_MOD_ENABLE 1
#define LOG_MOD_NAME   "KHEAP"
#include <log.h>

#include <mem.h>
#include <utils.h>
#include <mm/vmm.h>
#include <mm/kheap.h>

typedef struct block_header block_header_t;

struct block_header {
    block_header_t* next;      // doubly linked list pointer to next free block
    block_header_t* prev;      // back link for O(1) removal
    uint32_t        magic;     // KHEAP_MAGIC_* sentinel for free vs allocated checks
    uint16_t        order;     // buddy order: block size is 2^order bytes
    uint16_t        reserved;  // padding/unused but cleared when splitting
    uint32_t        requested; // number of user-facing bytes requested (for realloc)
};

typedef struct {
    uintptr_t       base;                          // virtual start address of the managed heap pool
    size_t          size;                          // total bytes currently under management
    uint32_t        min_order;                     // smallest allowable order (power-of-two block)
    uint32_t        max_order;                     // largest order currently active
    uint32_t        order_count;                   // number of entries in free_lists[]
    block_header_t* free_lists[KHEAP_MAX_ORDERS];  // per-order singly linked free lists
    size_t          used_bytes;                    // running total of bytes handed out
    size_t          allocations;                   // number of outstanding allocations
    size_t          map_log_budget;                // rate-limits noisy debugging prints
} buddy_state_t;

static heap_t        g_kernel_heap;          // global heap struct given to kmalloc/free wrappers
static buddy_state_t g_kernel_buddy_state;   // state storage for the global heap
static bool          g_kernel_heap_ready = false; // lazily initialized guard

static inline uintptr_t align_down(uintptr_t value, uintptr_t alignment)
{
    // Round an address downward to a power-of-two boundary.
    return value & ~(alignment - 1U);
}

static inline uintptr_t align_up(uintptr_t value, uintptr_t alignment)
{
    // Round an address upward; used to keep heap extents aligned to orders.
    return (value + alignment - 1U) & ~(alignment - 1U);
}

static inline size_t order_to_size(uint32_t order)
{
    // Convert an order into a byte size (2^order).
    return (size_t)1U << order;
}

static inline uint32_t size_to_order(size_t size)
{
    // Find the smallest order whose block can fit `size`.
    if (size <= 1) {
        return 0;
    }

    uint32_t order = 0;
    size--;
    while (size > 0) {
        size >>= 1U;
        order++;
    }
    return order;
}

static inline uint32_t order_index(const buddy_state_t* state, uint32_t order)
{
    // Translate an absolute order into an index inside free_lists[].
    return order - state->min_order;
}

static void list_push(block_header_t** head, block_header_t* block)
{
    // Insert at front for O(1) push; new frees/splits happen frequently.
    block->magic = KHEAP_MAGIC_FREE;
    block->next  = *head;
    block->prev  = NULL;
    if (*head != NULL) {
        (*head)->prev = block;
    }
    *head = block;
}

static void list_remove(block_header_t** head, block_header_t* block)
{
    // Remove a block from a doubly linked list in O(1) time.
    if (block->prev != NULL) {
        block->prev->next = block->next;
    } else {
        *head = block->next;
    }
    if (block->next != NULL) {
        block->next->prev = block->prev;
    }
    block->next = NULL;
    block->prev = NULL;
}

static void add_block_to_free_list(buddy_state_t* state, block_header_t* block,
                                   uint32_t order)
{
    // Link the block into the list corresponding to its order.
    block->order = (uint16_t)order;
    uint32_t idx = order_index(state, order);
    if (idx >= state->order_count) {
        LOG_ERROR("Attempt to add block with invalid order %u\n", order);
        return;
    }
    list_push(&state->free_lists[idx], block);
}

static block_header_t* find_block_in_list(block_header_t* head,
                                          uintptr_t address)
{
    // Linear search; used during coalesce to locate the buddy block. O(n) on the list.
    block_header_t* current = head;
    while (current != NULL) {
        if ((uintptr_t)current == address) {
            return current;
        }
        current = current->next;
    }
    return NULL;
}

static block_header_t* split_block_down(buddy_state_t* state,
                                        block_header_t* block,
                                        uint32_t from_order,
                                        uint32_t target_order)
{
    // Repeatedly cut a large block in half until we reach the target order.
    uint32_t current_order = from_order;
    uintptr_t block_addr   = (uintptr_t)block;

    while (current_order > target_order) {
        current_order--;
        size_t half_size       = order_to_size(current_order);
        uintptr_t buddy_addr   = block_addr + half_size;
        block_header_t* buddy  = (block_header_t*)buddy_addr;
        buddy->requested       = 0;
        buddy->reserved        = 0;
        // Each split yields a new free buddy; push it onto the smaller order list.
        add_block_to_free_list(state, buddy, current_order);
    }

    block_header_t* final_block = (block_header_t*)block_addr;
    final_block->order          = (uint16_t)target_order;
    final_block->reserved       = 0;
    final_block->requested      = 0;
    return final_block;
}

static block_header_t* obtain_block(buddy_state_t* state, uint32_t order)
{
    // Try to find a free block at the requested order, splitting larger ones if needed.
    if (order < state->min_order || order > state->max_order) {
        return NULL;
    }

    uint32_t idx = order_index(state, order);

    for (uint32_t current = idx; current < state->order_count; current++) {
        // Climb up the orders until we find something to split. Worst-case O(number of orders).
        block_header_t* head = state->free_lists[current];
        if (head == NULL) {
            continue;
        }

        list_remove(&state->free_lists[current], head);

        uint32_t block_order = state->min_order + current;
        block_header_t* result =
            split_block_down(state, head, block_order, order);

        result->magic     = KHEAP_MAGIC_ALLOC;
        result->next      = NULL;
        result->prev      = NULL;
        result->requested = 0;
        return result;
    }
    return NULL;
}

static void coalesce_and_insert(buddy_state_t* state, block_header_t* block,
                                uint32_t order)
{
    uintptr_t base = state->base;
    uintptr_t addr = (uintptr_t)block;

    size_t block_size = order_to_size(order);

    while (order < state->max_order) {
        // Compute the buddy address by flipping the relevant bit in the offset.
        uintptr_t offset     = addr - base;
        uintptr_t buddy_addr = base + (offset ^ block_size);

        if (buddy_addr < base) {
            break;
        }
        if (buddy_addr >= (base + state->size)) {
            break;
        }

        block_header_t* buddy =
            find_block_in_list(state->free_lists[order_index(state, order)],
                               buddy_addr);

        if (buddy == NULL) {
            break;
        }
        if (buddy->magic != KHEAP_MAGIC_FREE) {
            break;
        }
        if (buddy->order != order) {
            break;
        }

        list_remove(&state->free_lists[order_index(state, order)], buddy);

        if (buddy_addr < addr) {
            addr = buddy_addr;
        }

        block = (block_header_t*)addr;
        order++;
        block_size <<= 1U;
    }

    add_block_to_free_list(state, (block_header_t*)addr, order);
}

static bool populate_initial_blocks(buddy_state_t* state, uintptr_t start,
                                    size_t size, size_t* consumed_out)
{
    // Walk the heap range and seed free lists with as many large blocks as possible.
    uintptr_t cursor  = start;
    size_t    remain  = size;

    while (remain >= order_to_size(state->min_order)) {
        uint32_t order      = state->max_order;
        size_t   block_size = order_to_size(order);

        while (order > state->min_order && block_size > remain) {
            // Shrink until the block fits the leftover span.
            order--;
            block_size >>= 1U;
        }

        if (block_size > remain) {
            return false;
        }

        block_header_t* block = (block_header_t*)cursor;
        block->next           = NULL;
        block->prev           = NULL;
        block->requested      = 0;
        block->reserved       = 0;
        add_block_to_free_list(state, block, order);

        cursor += block_size;
        remain -= block_size;
    }

    size_t consumed = cursor - start;
    if (consumed_out != NULL) {
        *consumed_out = consumed;
    }

    if (remain != 0) {
        LOG_ERROR("Heap init leftover %u bytes lost\n", (uint32_t)remain);
    }

    return true;
}

static uint32_t compute_max_order(uintptr_t start, uintptr_t end)
{
    // Pick the largest power-of-two order that fits within [start, end).
    uintptr_t size = end - start;
    uint32_t order = size_to_order(size);
    if (order < KHEAP_MIN_ORDER) {
        return KHEAP_MIN_ORDER;
    }
    if (order > 31U) {
        order = 31U;
    }
    while (order > KHEAP_MIN_ORDER) {
        if (order_to_size(order) <= size) {
            break;
        }
        order--;
    }
    return order;
}

static buddy_state_t* get_state(heap_t* heap)
{
    // Heaps store a pointer-sized `state`; cast it back to buddy_state_t.
    return (buddy_state_t*)heap->state;
}

heap_t* get_kernel_heap(void)
{
    // Lazy initialization avoids static constructors; called by malloc/free wrappers.
    if (g_kernel_heap_ready == false) {
        memset(&g_kernel_heap, 0, sizeof(g_kernel_heap));
        memset(&g_kernel_buddy_state, 0, sizeof(g_kernel_buddy_state));
        g_kernel_heap.state = &g_kernel_buddy_state;
        g_kernel_heap_ready = true;
    }
    return &g_kernel_heap;
}

void kheap_init(heap_t* heap, void* start, size_t size, size_t max_size_hint,
                bool is_supervisor, bool is_readonly)
{
    // Main entry point: prepares a heap slab backed by virtual memory.
    if (heap == NULL) {
        return;
    }

    if (heap->state == NULL) {
        LOG_ERROR("kheap_init requires heap->state to be pre-initialized\n");
        return;
    }

    buddy_state_t* state = get_state(heap);
    memset(state, 0, sizeof(*state));
    state->min_order      = KHEAP_MIN_ORDER;
    state->map_log_budget = 6;

    uintptr_t raw_start = (uintptr_t)start;
    uintptr_t raw_end   = raw_start + size;

    uintptr_t aligned_start = align_up(raw_start, order_to_size(state->min_order)); // ensure base aligns to smallest block
    uintptr_t aligned_end   = align_down(raw_end, order_to_size(state->min_order));

    if (aligned_end <= aligned_start) {
        aligned_start = raw_start;
        aligned_end   = raw_end;
    }

    size_t aligned_size = aligned_end - aligned_start;

    state->max_order = compute_max_order(aligned_start, aligned_end);
    if (state->max_order < state->min_order) {
        state->max_order = state->min_order;
    }

    state->order_count = state->max_order - state->min_order + 1;
    if (state->order_count > KHEAP_MAX_ORDERS) {
        LOG_ERROR("Heap order count %u exceeds limit %u\n",
                  state->order_count, KHEAP_MAX_ORDERS);
        state->order_count = KHEAP_MAX_ORDERS;
        state->max_order   = state->min_order + state->order_count - 1;
    }

    state->base = aligned_start;
    state->size = aligned_size;

    heap->start = aligned_start;
    heap->is_supervisor = is_supervisor ? 1 : 0;
    heap->is_readonly   = is_readonly ? 1 : 0;

    pagedir_t* kernel_dir = vmm_get_kerneldir();
    if (kernel_dir == NULL) {
        LOG_ERROR("kheap_init requires a kernel page directory for mapping\n");
        return;
    }

    if (aligned_size > 0) {
        bool mapped_ok = vmm_alloc_region(kernel_dir, (void*)aligned_start, aligned_size,
                                          PTE_PRESENT | PTE_WRITABLE);
        if (mapped_ok == false) {
            LOG_ERROR("Failed to map heap region [%p, %p)\n",
                      (void*)aligned_start, (void*)aligned_end);
            return;
        }
    }

    memset((void*)aligned_start, 0, aligned_size); // scrub old data before handing blocks out

    for (uint32_t i = 0; i < state->order_count; i++) {
        // Ensure lists start empty; populate_initial_blocks will push nodes.
        state->free_lists[i] = NULL;
    }

    size_t managed_bytes = 0;
    bool seeded_blocks = populate_initial_blocks(state, aligned_start, aligned_size,
                                                 &managed_bytes);
    if (seeded_blocks == false) {
        LOG_ERROR("Failed to seed initial buddy blocks\n");
        return;
    }

    if (managed_bytes == 0) {
        LOG_ERROR("No usable memory for heap after initialization\n");
        return;
    }

    size_t usable_bytes = managed_bytes;
    if (max_size_hint > 0 && max_size_hint < usable_bytes) {
        usable_bytes = max_size_hint;
    }

    state->size = usable_bytes;
    heap->end   = aligned_start + usable_bytes;
    if (usable_bytes > UINT32_MAX) {
        heap->max_size = UINT32_MAX;
    } else {
        heap->max_size = (uint32_t)usable_bytes;
    }

    LOG_P("Kernel heap initialized at %p size=%u bytes orders [%u..%u]\n",
          (void*)aligned_start, (uint32_t)usable_bytes,
          state->min_order, state->max_order);
}

static void* do_kmalloc(heap_t* heap, size_t size)
{
    // Internal kmalloc so the public wrapper can be reused by krealloc.
    if (heap == NULL) {
        return NULL;
    }
    if (heap->state == NULL) {
        return NULL;
    }
    if (size == 0) {
        return NULL;
    }

    buddy_state_t* state = get_state(heap);

    size_t total_size = size + sizeof(block_header_t);
    size_t block_size = order_to_size(state->min_order);
    uint32_t order    = state->min_order;

    size_t max_block_size = order_to_size(state->max_order);
    if (total_size > max_block_size) {
        LOG_ERROR("kmalloc request %u bytes cannot be satisfied (order overflow)\n",
                  (uint32_t)size);
        return NULL;
    }

    if (total_size > state->size - state->used_bytes) {
        LOG_ERROR("kmalloc request %u bytes cannot be satisfied (heap limit)\n",
                  (uint32_t)size);
        return NULL;
    }

    while (block_size < total_size && order < state->max_order) {
        // Keep doubling until the block can hold header + payload.
        block_size <<= 1U;
        order++;
    }

    if (block_size < total_size) {
        LOG_ERROR("kmalloc request %u bytes cannot be satisfied (order overflow)\n",
                  (uint32_t)size);
        return NULL;
    }

    block_header_t* block = obtain_block(state, order);
    if (block == NULL) {
        LOG_ERROR("kmalloc out of memory for order %u\n", order);
        return NULL;
    }

    block->magic     = KHEAP_MAGIC_ALLOC;
    block->requested = (uint32_t)size;

    state->used_bytes += block_size;
    state->allocations++;

    if (state->map_log_budget > 0) {
        LOG_DEBUG("kmalloc -> block=%p order=%u size=%u req=%u\n",
                  block, order, (uint32_t)block_size, (uint32_t)size);
        state->map_log_budget--;
    }

    return (void*)((uintptr_t)block + sizeof(block_header_t));
}

void* kmalloc(heap_t* heap, size_t size)
{
    // Public allocator entry point for systems that manage multiple heaps.
    return do_kmalloc(heap, size);
}

static void do_kfree(heap_t* heap, void* ptr)
{
    // Protected free: validates magic, order, and range before coalescing.
    if (heap == NULL) {
        return;
    }
    if (heap->state == NULL) {
        return;
    }
    if (ptr == NULL) {
        return;
    }

    buddy_state_t* state = get_state(heap);

    uintptr_t user_addr = (uintptr_t)ptr;
    if (user_addr < heap->start + sizeof(block_header_t) ||
        user_addr >= heap->end) {
        LOG_ERROR("kfree pointer %p out of range\n", ptr);
        return;
    }

    block_header_t* block =
        (block_header_t*)(user_addr - sizeof(block_header_t));

    if (block->magic != KHEAP_MAGIC_ALLOC) {
        LOG_ERROR("kfree detected invalid or double free at %p (magic=0x%08x)\n",
                  ptr, block->magic);
        return;
    }

    uint32_t order = block->order;
    if (order < state->min_order || order > state->max_order) {
        LOG_ERROR("kfree block order %u out of range\n", order);
        return;
    }

    size_t block_size = order_to_size(order);
    if (((uintptr_t)block - state->base) % block_size != 0) {
        LOG_ERROR("kfree block %p not aligned for order %u\n", block, order);
        return;
    }

    if (state->used_bytes >= block_size) {
        state->used_bytes -= block_size;
    } else {
        state->used_bytes = 0;
    }
    if (state->allocations > 0) {
        state->allocations--;
    }

    block->magic = KHEAP_MAGIC_FREE;
    block->requested = 0;
    coalesce_and_insert(state, block, order);
}

void kfree(heap_t* heap, void* ptr)
{
    // Wrapper for symmetry with kmalloc; keeps future accounting hooks together.
    do_kfree(heap, ptr);
}

void* krealloc(heap_t* heap, void* ptr, size_t new_size)
{
    // Resize by allocating a new block when the old one is too small.
    if (ptr == NULL) {
        return kmalloc(heap, new_size);
    }

    if (new_size == 0) {
        kfree(heap, ptr);
        return NULL;
    }

    if (heap == NULL) {
        return NULL;
    }
    if (heap->state == NULL) {
        return NULL;
    }

    uintptr_t user_addr  = (uintptr_t)ptr;
    block_header_t* block =
        (block_header_t*)(user_addr - sizeof(block_header_t));

    if (block->magic != KHEAP_MAGIC_ALLOC) {
        LOG_ERROR("krealloc detected invalid block %p\n", ptr);
        return NULL;
    }

    size_t block_size = order_to_size(block->order);
    size_t usable     = block_size - sizeof(block_header_t);

    if (new_size <= usable) {
        block->requested = (uint32_t)new_size;
        return ptr;
    }

    void* new_mem = kmalloc(heap, new_size);
    if (new_mem == NULL) {
        return NULL;
    }

    size_t copy_size = block->requested;
    if (copy_size > new_size) {
        copy_size = new_size;
    }
    memcpy(new_mem, ptr, copy_size);
    kfree(heap, ptr);
    return new_mem;
}

void kheap_get_stats(heap_t* heap, kheap_stats_t* out_stats)
{
    // Export heap totals so tests/tools can observe allocator pressure.
    if (heap == NULL) {
        return;
    }
    if (heap->state == NULL) {
        return;
    }
    if (out_stats == NULL) {
        return;
    }

    buddy_state_t* state = get_state(heap);
    out_stats->total_bytes = state->size;
    out_stats->used_bytes  = state->used_bytes;
}

void* malloc(size_t size)
{
    // libc-style convenience wrapper that uses the kernel heap singleton.
    return kmalloc(get_kernel_heap(), size);
}

void free(void* ptr)
{
    // libc-style free; mirrors userland API but still kernel-local.
    kfree(get_kernel_heap(), ptr);
}

void* realloc(void* ptr, size_t size)
{
    // libc-style realloc hooking into the buddy allocator under the hood.
    return krealloc(get_kernel_heap(), ptr, size);
}

// Cheat Sheet:
// Key concepts:
// - Buddy allocator manages power-of-two blocks; order N == 2^N bytes.
// - Each free block carries a header with magic + order so frees can verify state.
// - Coalescing merges a block with its buddy when both are free to limit fragmentation.
// Common pitfalls:
// - User pointers point past the header; always subtract sizeof(block_header_t) to recover it.
// - Blocks must stay aligned to their size; misaligned frees trigger guard logs.
// - The heap expects its memory to be mapped; ensure kheap_init ran after VMM setup.
// How this works:
// - kheap_init aligns the requested range, maps it if needed, and seeds free lists.
// - kmalloc computes the smallest order that fits header+payload, splitting larger blocks.
// - kfree validates magic/order, then coalesces upward while buddies match.
// - krealloc reuses the same block when the new size still fits; otherwise allocate/copy/free.
