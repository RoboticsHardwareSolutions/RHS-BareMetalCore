/**
 * @file memmgr.h
 * RHS: memory management API and glue
 */

#pragma once

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// define for test case "link against rhs memmgr"
#define RHS_MEMMGR_GUARD 1

/** Initialize memmgr. Must run before the first printf()/vprintf() call (or
 * anything else that can reach newlib's internal allocator) - see memmgr.c.
 */
void memmgr_init(void);

/** Get free heap size
 *
 * @return     free heap size in bytes
 */
size_t memmgr_get_free_heap(void);

/** Get total heap size
 *
 * @return     total heap size in bytes
 */
size_t memmgr_get_total_heap(void);

/** Get heap watermark
 *
 * @return     minimum heap in bytes
 */
size_t memmgr_get_minimum_free_heap(void);



#ifdef __cplusplus
}
#endif
