#include "memmgr.h"
#include "check.h"
#include "log.h"
#include "kernel.h"
#include "mutex.h"
#include <string.h>
#include "FreeRTOS.h"

extern void*  pvPortMalloc(size_t xSize);
extern void   vPortFree(void* pv);
extern size_t xPortGetFreeHeapSize(void);
extern size_t xPortGetMinimumEverFreeHeapSize(void);

/* newlib calls _malloc_r/_calloc_r/_realloc_r/_free_r directly for its own
 * internal allocations, bypassing malloc()/free() below entirely - e.g. the
 * first printf()/vprintf() call lazily allocates stdout's stdio buffer via
 * __smakebuf_r -> _malloc_r (verified in the linked .elf). That allocator
 * runs on a second, completely separate heap grown by _sbrk() (core/src/
 * sysmem.c), and newlib's default __malloc_lock()/__malloc_unlock() are
 * empty stubs - so two tasks racing their first printf() can corrupt that
 * heap. Guard it with our own mutex instead of switching to nano.specs
 * (which still calls _malloc_r the same way) or leaving it unlocked. */
struct _reent;
static RHSMutex* newlib_malloc_mutex = NULL;

void memmgr_init(void)
{
    newlib_malloc_mutex = rhs_mutex_alloc(RHSMutexTypeNormal);
}

void __malloc_lock(struct _reent* reent)
{
    (void) reent;
    /* newlib_malloc_mutex is only set up by memmgr_init() - if something
     * reaches newlib's allocator before rhs_init() runs it, fall back to no
     * locking instead of rhs_mutex_acquire()'s rhs_assert(instance) crashing
     * what would otherwise be an early but harmless allocation. */
    if (newlib_malloc_mutex == NULL)
    {
        return;
    }
    rhs_mutex_acquire(newlib_malloc_mutex, rhs_kernel_is_running() ? RHSWaitForever : 0);
}

void __malloc_unlock(struct _reent* reent)
{
    (void) reent;
    if (newlib_malloc_mutex == NULL)
    {
        return;
    }
    rhs_mutex_release(newlib_malloc_mutex);
}

/* heap_2/heap_4/heap_5 share one BlockLink_t header layout (pxNextFreeBlock,
 * xBlockSize); heap_1 has no per-block header at all (bump allocator, never
 * frees) and heap_3 just wraps the C library's own malloc/free - neither is
 * compatible with reading a header below. None of them expose a public
 * size-query API, so realloc() mirrors the shared header to recover the old
 * block's usable size - same kind of internal-layout reliance already used
 * in mutex.c for the FreeRTOS queue type. configENABLE_HEAP_PROTECTOR is off
 * project-wide, so the header carries no extra canary fields.
 *
 * RHS_MEMMGR_FREERTOS_HEAP is threaded in from FREERTOS_HEAP by
 * thirdparty/rhs/CMakeLists.txt specifically so changing the heap variant
 * there fails the build here instead of silently corrupting memory. */
#if !defined(RHS_MEMMGR_FREERTOS_HEAP)
#    error "RHS_MEMMGR_FREERTOS_HEAP is not defined - see thirdparty/rhs/CMakeLists.txt"
#elif (RHS_MEMMGR_FREERTOS_HEAP != 2) && (RHS_MEMMGR_FREERTOS_HEAP != 4) && (RHS_MEMMGR_FREERTOS_HEAP != 5)
#    error \
        "realloc() below assumes heap_2/heap_4/heap_5's BlockLink_t header layout to recover the old block size. heap_1 has no per-block header and heap_3 wraps the C library's own malloc/free - both are incompatible; rework rhs_memmgr_block_usable_size() (or realloc() itself) before switching FREERTOS_HEAP to this value."
#endif

typedef struct
{
    void*  next_free_block;
    size_t block_size;
} RHSHeapBlockLink;

#define RHS_HEAP_BLOCK_ALLOCATED_BIT (((size_t) 1) << ((sizeof(size_t) * 8U) - 1U))

static size_t rhs_memmgr_block_usable_size(void* ptr)
{
    static const size_t heap_struct_size =
        (sizeof(RHSHeapBlockLink) + (portBYTE_ALIGNMENT - 1)) & ~((size_t) portBYTE_ALIGNMENT_MASK);

    RHSHeapBlockLink* link = (RHSHeapBlockLink*) ((uint8_t*) ptr - heap_struct_size);
    return (link->block_size & ~RHS_HEAP_BLOCK_ALLOCATED_BIT) - heap_struct_size;
}

void* malloc(size_t size)
{
    void* p = pvPortMalloc(size);
    return p;
}

void free(void* ptr)
{
    vPortFree(ptr);
}

void* realloc(void* ptr, size_t size)
{
    if (size == 0)
    {
        vPortFree(ptr);
        return NULL;
    }

    void* p = pvPortMalloc(size);
    if (p == NULL)
    {
        return NULL;
    }

    if (ptr != NULL)
    {
        size_t old_size = rhs_memmgr_block_usable_size(ptr);
        memcpy(p, ptr, old_size < size ? old_size : size);
        vPortFree(ptr);
    }

    return p;
}

void* calloc(size_t nmemb, size_t size)
{
    void* p = pvPortMalloc(nmemb * size);
    if (p != NULL)
    {
        memset(p, 0, nmemb * size);
    }
    return p;
}

char* strdup(const char* s)
{
    rhs_assert(s != NULL);

    size_t siz = strlen(s) + 1;
    char*  y   = calloc(1, siz);
    rhs_assert(y != NULL);
    memcpy(y, s, siz);

    return y;
}

size_t memmgr_get_free_heap(void)
{
    return xPortGetFreeHeapSize();
}

size_t memmgr_get_total_heap(void)
{
    return configTOTAL_HEAP_SIZE;
}

size_t memmgr_get_minimum_free_heap(void)
{
    return xPortGetMinimumEverFreeHeapSize();
}
