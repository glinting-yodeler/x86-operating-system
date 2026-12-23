
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define LOG_MOD_ENABLE 1
#define LOG_MOD_NAME   "KMM"
#include <log.h>

#include <mem.h>
#include <utils.h>
#include <mm/kmm.h>

extern uint32_t kernel_start;
extern uint32_t kernel_end;

#define BITMAP_WORD_BITS 32U
#define KMM_LOW_MEM_FRAMES (0x00100000U / _KMM_BLOCK_SIZE) // frames below 1MB stay reserved

#define KMM_ASSERT(cond, msg)                                               \
    do {                                                                    \
        if (!(cond)) {                                                      \
            LOG_ERROR("KMM assert failed: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
        }                                                                   \
    } while (0)

static uint32_t*  kmm_bitmap           = NULL; // points at the bitmap in virtual memory (physmap)
static uint32_t   kmm_bitmap_dwords    = 0;    // length of the bitmap in 32-bit words
static size_t     kmm_bitmap_bytes     = 0;    // cached size for memset operations
static uintptr_t  kmm_bitmap_phys      = 0;    // physical address where the bitmap lives
static uint32_t   kmm_total_frames     = 0;    // total number of frames the KMM can manage
static uint32_t   kmm_used_frames      = 0;    // running count of frames marked as in-use
static uint32_t   kmm_first_free_hint  = 1;    // heuristic starting point for allocations
static uint32_t   kmm_alloc_log_budget = 4;    // limits verbose logging so boot logs stay short
static uint64_t   kmm_total_usable     = 0;    // total bytes firmware says are usable
static bool       kmm_initialized      = false; // guards against double initialization

/* convert a physical byte address into the frame index (4KB units) */
static inline uint32_t frame_index_from_phys(uintptr_t phys)
{
    // Each bit tracks a 4 KB block, so divide the physical address by block size.
    return (uint32_t)(phys / _KMM_BLOCK_SIZE);
}

/* convert a frame index back to the physical byte address of that frame */
static inline uintptr_t phys_from_frame_index(uint32_t index)
{
    // Turn a frame index back into a byte address by multiplying by block size.
    return (uintptr_t)index * _KMM_BLOCK_SIZE;
}

/* align a 64-bit value upwards to the provided boundary */
static inline uint64_t align_up_u64(uint64_t value, uint64_t alignment)
{
    // Classic power-of-two alignment: round up to the next multiple.
    return (value + alignment - 1ULL) & ~(alignment - 1ULL);
}

/* align an address stored in uintptr_t upwards to the provided boundary */
static inline uintptr_t align_up_uintptr(uintptr_t value, uintptr_t alignment)
{
    // Same alignment logic but for pointer-sized integers.
    return (value + alignment - 1U) & ~(alignment - 1U);
}

/* check whether the bit for a frame is set (meaning the frame is used) */
static inline bool bitmap_bit_test(uint32_t idx)
{
    // Load the 32-bit bucket and test the specific bit for "used" state.
    uint32_t word = kmm_bitmap[idx / BITMAP_WORD_BITS];
    uint32_t bit  = idx % BITMAP_WORD_BITS;
    return (word & (1U << bit)) != 0U;
}

/* mark the frame as used inside the bitmap */
static inline void bitmap_bit_set(uint32_t idx)
{
    // Setting a bit marks the frame as reserved/allocated.
    kmm_bitmap[idx / BITMAP_WORD_BITS] |= (1U << (idx % BITMAP_WORD_BITS));
}

/* mark the frame as free inside the bitmap */
static inline void bitmap_bit_clear(uint32_t idx)
{
    // Clearing a bit marks the frame as free for allocation.
    kmm_bitmap[idx / BITMAP_WORD_BITS] &= ~(1U << (idx % BITMAP_WORD_BITS));
}

/* change the state of a single frame and update counters if the state flipped */
static void mark_frame(uint32_t idx, bool used)
{
    // Out-of-range frames come from buggy firmware entries, so ignore them.
    if (idx >= kmm_total_frames) {
        return;
    }

    bool currently_used = bitmap_bit_test(idx);
    // Update the bitmap only when we need to flip the bit: avoids counter drift.
    if (used == true) {
        if (currently_used == false) {
            bitmap_bit_set(idx);
            kmm_used_frames++;
        }
    } else {
        if (currently_used == true) {
            bitmap_bit_clear(idx);
            KMM_ASSERT(kmm_used_frames > 0, "used_frames underflow");
            if (kmm_used_frames > 0) {
                kmm_used_frames--;
            }
            if (idx < kmm_first_free_hint) {
                // Push the hint backwards so future searches cover the freed hole.
                kmm_first_free_hint = idx;
            }
        }
    }
}

/* mark an entire range with the supplied state (used or free) */
static void mark_range(uint32_t start_idx, uint32_t end_idx, bool used)
{
    // Defensive bounds checks: BIOS tables sometimes lie or overlap entries.
    if (start_idx >= kmm_total_frames) {
        return;
    }
    if (end_idx > kmm_total_frames) {
        end_idx = kmm_total_frames;
    }

    // Linear pass through the frame range: O(n) in number of frames touched.
    for (uint32_t idx = start_idx; idx < end_idx; idx++) {
        if (used == false && idx < KMM_LOW_MEM_FRAMES) {
            // Leave the traditional low-memory area reserved for real-mode code.
            continue;
        }
        mark_frame(idx, used);
    }
}

/* initialize the physical memory manager by building the frame bitmap */
void kmm_init(void)
{
    // Safe in case early boot code accidentally runs this twice.
    if (kmm_initialized == true) {
        LOG_DEBUG("kmm_init called twice, ignoring\n");
        return;
    }

    e801_memsize_t* memsize = (e801_memsize_t*)(uintptr_t)MEM_SIZE_LOC; // fallback legacy memory info
    uint32_t        entry_count =
        *((uint32_t*)(uintptr_t)MEM_MAP_ENTRY_COUNT_LOC);
    e820_entry_t* entries = (e820_entry_t*)(uintptr_t)MEM_MAP_LOC;

    uint64_t highest_addr = 0;
    kmm_total_usable       = 0;

    for (uint32_t i = 0; i < entry_count; i++) {
        // Traverse the BIOS E820 table entries to find usable ranges.
        uint64_t base =
            ((uint64_t)entries[i].baseHigh << 32) | entries[i].baseLow;
        uint64_t length =
            ((uint64_t)entries[i].lengthHigh << 32) | entries[i].lengthLow;

        if (length == 0) {
            continue;
        }

        uint64_t end = base + length;
        if (end > highest_addr) {
            highest_addr = end;
        }

        if (entries[i].type == 1) {
            // Type 1 == "usable RAM" in the E820 spec.
            kmm_total_usable += length;
        }
    }

    if (highest_addr == 0) {
        // Some BIOSes only fill the 16-bit e801 structure; use it if present.
        uint64_t size_bytes = 0x100000ULL;
        if (memsize != NULL) {
            size_bytes += (uint64_t)memsize->memLow * 1024ULL;
            size_bytes += (uint64_t)memsize->memHigh * 64ULL * 1024ULL;
        }
        highest_addr       = size_bytes;
        kmm_total_usable   = size_bytes;
    }

    if (highest_addr == 0) {
        LOG_ERROR("Unable to determine physical memory layout\n");
        return;
    }

    if (highest_addr > 0x100000000ULL) {
        // Hardware limitation: we only manage the first 4 GB.
        highest_addr = 0x100000000ULL;
    }

    kmm_total_frames = (uint32_t)(align_up_u64(highest_addr, _KMM_BLOCK_SIZE) /
                                  _KMM_BLOCK_SIZE);
    if (kmm_total_frames == 0) {
        LOG_ERROR("Physical memory map produced zero frames\n");
        return;
    }

    const uint64_t physmap_window_bytes =
        0x100000000ULL - (uint64_t)PHYSMAP_BASE;
    if (physmap_window_bytes < _KMM_BLOCK_SIZE) {
        LOG_ERROR("Physmap window too small to manage frames\n");
        return;
    }

    uint32_t max_frames_supported =
        (uint32_t)(physmap_window_bytes / _KMM_BLOCK_SIZE);

    if (kmm_total_frames > max_frames_supported) {
        // If we saw more RAM than we can map, silently clamp so physmap works.
        LOG_P("Clamping frame count %u -> %u to fit physmap window\n",
              kmm_total_frames, max_frames_supported);
        kmm_total_frames = max_frames_supported;
        highest_addr = (uint64_t)kmm_total_frames * _KMM_BLOCK_SIZE;
    }

    uint64_t max_usable_bytes =
        (uint64_t)kmm_total_frames * _KMM_BLOCK_SIZE;
    if (kmm_total_usable > max_usable_bytes) {
        kmm_total_usable = max_usable_bytes;
    }

    uint64_t bitmap_bits       = kmm_total_frames;
    uint64_t bitmap_bytes_full = (bitmap_bits + 7ULL) / 8ULL;
    bitmap_bytes_full          = align_up_u64(bitmap_bytes_full, sizeof(uint32_t));

    if (bitmap_bytes_full == 0 || bitmap_bytes_full > UINT32_MAX) {
        LOG_ERROR("Bitmap size calculation overflow (%llu bytes)\n",
                  (unsigned long long)bitmap_bytes_full);
        return;
    }

    kmm_bitmap_bytes  = (size_t)bitmap_bytes_full;
    kmm_bitmap_dwords = (uint32_t)(bitmap_bytes_full / sizeof(uint32_t));

    uintptr_t kernel_phys_start =
        (uintptr_t)VIRT_TO_PHYS(&kernel_start);
    uintptr_t kernel_phys_end =
        (uintptr_t)VIRT_TO_PHYS(&kernel_end);

    kmm_bitmap_phys = align_up_uintptr(kernel_phys_end, _KMM_BLOCK_ALIGNMENT); // keep bitmap aligned for frame granularity

    kmm_bitmap = (uint32_t*)PHYS_TO_VIRT(kmm_bitmap_phys); // map through physmap so regular pointers work
    memset(kmm_bitmap, 0xFF, kmm_bitmap_bytes);

    kmm_used_frames     = kmm_total_frames;
    kmm_first_free_hint = 1;

    uint32_t usable_mb =
        (uint32_t)(kmm_total_usable / (1024ULL * 1024ULL));

    LOG_P("Bitmap @ phys 0x%08x (virt %p), %u bytes (%u dwords, ~%u frames)\n",
          (uint32_t)kmm_bitmap_phys, (void*)kmm_bitmap,
          (uint32_t)kmm_bitmap_bytes, kmm_bitmap_dwords, kmm_total_frames);
    LOG_P("BIOS reports ~%u MB of usable memory\n", usable_mb);

    for (uint32_t i = 0; i < entry_count; i++) {
        if (entries[i].type != 1) {
            continue;
        }

        uint64_t base =
            ((uint64_t)entries[i].baseHigh << 32) | entries[i].baseLow;
        uint64_t length =
            ((uint64_t)entries[i].lengthHigh << 32) | entries[i].lengthLow;

        if (base >= 0x100000000ULL || length == 0) {
            continue;
        }

        uint64_t max_length = 0x100000000ULL - base;
        if (length > max_length) {
            length = max_length;
        }

        uint32_t start_idx = (uint32_t)(base / _KMM_BLOCK_SIZE);
        uint64_t end       = base + length;
        uint32_t end_idx   = (uint32_t)(align_up_u64(end, _KMM_BLOCK_SIZE) /
                                        _KMM_BLOCK_SIZE);

        mark_range(start_idx, end_idx, false);
    }

    mark_range(0, (uint32_t)(0x00100000 / _KMM_BLOCK_SIZE), true); // keep the first MB reserved
    mark_range(frame_index_from_phys(kernel_phys_start),
               frame_index_from_phys(align_up_uintptr(
                   kernel_phys_end, _KMM_BLOCK_ALIGNMENT)),
               true);
    mark_range(frame_index_from_phys(kmm_bitmap_phys),
               frame_index_from_phys(align_up_uintptr(
                   kmm_bitmap_phys + (uintptr_t)kmm_bitmap_bytes,
                   _KMM_BLOCK_ALIGNMENT)),
               true); // reserve bitmap storage so we never allocate over it

    if (kmm_first_free_hint < 1) {
        kmm_first_free_hint = 1;
    }

    kmm_initialized = true;
}

/* update the bitmap for a caller-provided memory region */
void kmm_setup_memory_region(uint32_t base, uint32_t size, bool is_reserved)
{
    // Boot modules call this to mark temporary reserved or freed regions.
    if (kmm_bitmap == NULL) {
        return;
    }
    if (size == 0) {
        return;
    }

    uint64_t start = base;
    uint64_t end   = (uint64_t)base + size;

    if (end <= start) {
        return;
    }

    uint32_t start_idx = (uint32_t)(start / _KMM_BLOCK_SIZE);
    uint32_t end_idx =
        (uint32_t)(align_up_u64(end, _KMM_BLOCK_SIZE) / _KMM_BLOCK_SIZE);

    mark_range(start_idx, end_idx, is_reserved);
}

/* allocate one physical frame and return its physical address */
void* kmm_frame_alloc(void)
{
    // All future allocators depend on kmm_init running first.
    if (kmm_initialized == false) {
        LOG_ERROR("kmm_frame_alloc called before kmm_init\n");
        return NULL;
    }

    if (kmm_used_frames >= kmm_total_frames) {
        LOG_ERROR("Out of physical frames\n");
        return NULL;
    }

    uint32_t start_idx = kmm_first_free_hint;
    if (start_idx < 1) {
        start_idx = 1;
    }

    for (uint32_t idx = start_idx; idx < kmm_total_frames; idx++) {
        if (idx == 0) {
            continue;
        }

        if (bitmap_bit_test(idx) == false) {
            bitmap_bit_set(idx);
            kmm_used_frames++;
            kmm_first_free_hint = idx + 1;

            uintptr_t phys = phys_from_frame_index(idx);
            memset(PHYS_TO_VIRT(phys), 0, _KMM_BLOCK_SIZE); // zero out the fresh frame for safety
            if (kmm_alloc_log_budget > 0) {
                LOG_DEBUG("frame_alloc -> phys=0x%08x idx=%u\n",
                          (uint32_t)phys, idx);
                kmm_alloc_log_budget--;
            }
            return (void*)phys;
        }
    }

    for (uint32_t idx = 1; idx < start_idx; idx++) {
        // Fallback pass wraps around to check frames before the hint.
        if (bitmap_bit_test(idx) == false) {
            bitmap_bit_set(idx);
            kmm_used_frames++;
            kmm_first_free_hint = idx + 1;

            uintptr_t phys = phys_from_frame_index(idx);
           	memset(PHYS_TO_VIRT(phys), 0, _KMM_BLOCK_SIZE); // spelling kept, still zeroing the frame
            if (kmm_alloc_log_budget > 0) {
                LOG_DEBUG("frame_alloc -> phys=0x%08x idx=%u\n",
                          (uint32_t)phys, idx);
                kmm_alloc_log_budget--;
            }
            return (void*)phys;
        }
    }

    LOG_ERROR("Physical memory exhausted\n");
    return NULL;
}

/* return a previously allocated frame back to the free pool */
void kmm_frame_free(void* phys_addr)
{
    // Higher layers pass the physical address they no longer need.
    if (kmm_initialized == false) {
        return;
    }
    if (phys_addr == NULL) {
        return;
    }

    uintptr_t phys = (uintptr_t)phys_addr;

    if (IS_ALIGNED(phys, _KMM_BLOCK_ALIGNMENT) == false) {
        LOG_ERROR("Attempt to free unaligned frame phys=0x%08x\n",
                  (uint32_t)phys);
        return;
    }

    uint32_t idx = frame_index_from_phys(phys);
    if (idx >= kmm_total_frames) {
        LOG_ERROR("Attempt to free out-of-range frame phys=0x%08x\n",
                  (uint32_t)phys);
        return;
    }

    if (idx == 0) {
        LOG_DEBUG("Ignoring free of frame 0 (always reserved)\n");
        return;
    }

    if (bitmap_bit_test(idx) == false) {
        LOG_ERROR("Double free detected for phys=0x%08x\n", (uint32_t)phys);
        return;
    }

    bitmap_bit_clear(idx);
    KMM_ASSERT(kmm_used_frames > 0, "used_frames underflow on free");
    if (kmm_used_frames > 0) {
        kmm_used_frames--;
    }

    if (idx < kmm_first_free_hint) {
        // Encourage future allocations to reuse this low-index frame early.
        kmm_first_free_hint = idx;
    }
}

uint32_t kmm_get_total_frames(void)
{
    return kmm_total_frames;
}

uint32_t kmm_get_used_frames(void)
{
    return kmm_used_frames;
}

// Cheat Sheet:
// Key concepts:
// - Bitmap: each bit tracks a 4 KB physical frame; 1 = used, 0 = free.
// - Physmap: PHYS_TO_VIRT lets us treat physical addresses as normal pointers.
// - Low memory: frames below 1 MB stay reserved for legacy hardware/BIOS.
// Common pitfalls:
// - Forgetting to call kmm_init before requesting frames leaves the bitmap NULL.
// - Align all region sizes to _KMM_BLOCK_SIZE or you risk clipping frames.
// - Double frees show up as bitmap_bit_test == false; always keep magic assertions.
// How this works:
// - Parse BIOS tables to discover usable RAM, clamp to 4 GB window.
// - Reserve kernel, bitmap, and low-memory frames; mark everything else free.
// - Allocation scans from kmm_first_free_hint, zeroing frames before handing back.
// - Freeing clears the bit, updates counts, and nudges the hint toward the freed slot.
