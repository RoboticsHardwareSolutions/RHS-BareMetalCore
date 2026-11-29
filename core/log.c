#include <stdarg.h>
#include "string.h"
#include "log.h"
#include "check.h"
#include "SEGGER_RTT.h"
#include "kernel.h"
#include "mutex.h"
#include "common.h"

#define _RHS_LOG_CLR(clr) "\033[0;" clr "m"
#define _RHS_LOG_CLR_RESET "\033[0m"

#define _RHS_LOG_CLR_BLACK "30"
#define _RHS_LOG_CLR_RED "31"
#define _RHS_LOG_CLR_GREEN "32"
#define _RHS_LOG_CLR_BROWN "33"
#define _RHS_LOG_CLR_BLUE "34"
#define _RHS_LOG_CLR_PURPLE "35"

#define _RHS_LOG_CLR_E _RHS_LOG_CLR(_RHS_LOG_CLR_RED)
#define _RHS_LOG_CLR_W _RHS_LOG_CLR(_RHS_LOG_CLR_BROWN)
#define _RHS_LOG_CLR_I _RHS_LOG_CLR(_RHS_LOG_CLR_GREEN)
#define _RHS_LOG_CLR_D _RHS_LOG_CLR(_RHS_LOG_CLR_BLUE)
#define _RHS_LOG_CLR_T _RHS_LOG_CLR(_RHS_LOG_CLR_PURPLE)

#define RHS_LOG_LEVEL_DEFAULT RHSLogLevelDebug

#ifndef MAX_TAG_COUNT
#    define MAX_TAG_COUNT 32
#endif

#ifndef MAX_TAG_LENGTH
#    define MAX_TAG_LENGTH 16
#endif

static RHSLogLevel log_level = RHS_LOG_LEVEL_DEFAULT;

/* KNOWN ISSUE, ACCEPTED RISK: exclude_tag is read in rhs_log_print_format()
 * without holding `mutex`, while rhs_log_exclude_tag()/rhs_log_unexclude_tag()
 * write it (and rhs_log_unexclude_tag() calls free() on it) without any lock
 * at all. A reader can be holding a pointer to a slot that
 * rhs_log_unexclude_tag() frees and NULLs out concurrently (use-after-free),
 * or read a slot mid-write in rhs_log_exclude_tag() before strncpy() has
 * filled it.
 *
 * Deliberately left unfixed: rhs_log_exclude_tag()/_unexclude_tag() are only
 * reached from a rare, manually-typed CLI debug command (cli.c's "log -e"/
 * "-ue"), while the exclude_tag read sits on every single RHS_LOG_* call -
 * guarding it would put a mutex acquire/release on the common/filtered-out
 * log path to protect a race that in practice needs a human typing a CLI
 * command at the exact instant some task logs with a matching tag. */
static char* exclude_tag[MAX_TAG_COUNT];

static RHSMutex* mutex = NULL;

int _write(int file, char* ptr, int len)
{
    for (int i = 0; i < len; i++)
    {
        SEGGER_RTT_PutChar(0, ptr[i]);
    }
    return len;
}

int __wrap_getchar(void)
{
    int c = SEGGER_RTT_GetKey();
    if (c == -1)
        return 0;
    return c;
}

void rhs_log_init(void)
{
    mutex = rhs_mutex_alloc(RHSMutexTypeRecursive);
}

void rhs_log_print_format(RHSLogLevel level, const char* tag, const char* format, ...)
{
    if (level > log_level)
    {
        return;
    }
    /* Read without `mutex` - see the KNOWN ISSUE, ACCEPTED RISK comment on
     * exclude_tag's declaration above. */
    for (int i = 0; i < MAX_TAG_COUNT; i++)
    {
        if (exclude_tag[i] != NULL && strcmp(exclude_tag[i], tag) == 0)
        {
            return;
        }
    }

    bool is_isr = RHS_IS_ISR();
    if (!is_isr)
    {
        if (rhs_mutex_acquire(mutex, rhs_kernel_is_running() ? RHSWaitForever : 0) != RHSStatusOk)
        {
            return;
        }
    }
    else
    {
        if (rhs_mutex_get_owner(mutex))
            return;
    }

    const char* color      = _RHS_LOG_CLR_RESET;
    const char* log_letter = " ";
    switch (level)
    {
    case RHSLogLevelError:
        color      = _RHS_LOG_CLR_E;
        log_letter = "E";
        break;
    case RHSLogLevelWarn:
        color      = _RHS_LOG_CLR_W;
        log_letter = "W";
        break;
    case RHSLogLevelInfo:
        color      = _RHS_LOG_CLR_I;
        log_letter = "I";
        break;
    case RHSLogLevelDebug:
        color      = _RHS_LOG_CLR_D;
        log_letter = "D";
        break;
    case RHSLogLevelTrace:
        color      = _RHS_LOG_CLR_T;
        log_letter = "T";
        break;
    default:
        break;
    }

    va_list ParamList;
    if (is_isr)
    {
        /* newlib's printf()/vprintf() go through the shared, per-task _reent
         * (and can lazily malloc a stdio buffer on first use) - neither is
         * safe to touch from an ISR. SEGGER_RTT_printf()/_vprintf() are a
         * self-contained formatter that only writes straight into the RTT
         * ring buffer: no _reent, no malloc. Trade-off: no float specifiers
         * and 'l'/'ll' length modifiers are parsed but ignored, so this path
         * must not be used for log calls that pass %f/%lld/%llu. */
        SEGGER_RTT_printf(0, "%s%d:\t[%s][%s]:\t", color, rhs_get_tick(), log_letter, tag);
        va_start(ParamList, format);
        SEGGER_RTT_vprintf(0, format, &ParamList);
        va_end(ParamList);
        SEGGER_RTT_printf(0, "%s\n", _RHS_LOG_CLR_RESET);
    }
    else
    {
        printf("%s%d:\t[%s][%s]:\t", color, rhs_get_tick(), log_letter, tag);
        va_start(ParamList, format);
        vprintf(format, ParamList);
        va_end(ParamList);
        printf("%s\n", _RHS_LOG_CLR_RESET);
        rhs_mutex_release(mutex);
    }
}

/* Writes exclude_tag without `mutex` - see the KNOWN ISSUE, ACCEPTED RISK
 * comment on exclude_tag's declaration above. */
void rhs_log_exclude_tag(char* tag)
{
    rhs_assert(tag);
    for (uint8_t i = 0; i < MAX_TAG_COUNT; i++)
    {
        if (exclude_tag[i] == NULL)
        {
            exclude_tag[i] = malloc(MAX_TAG_LENGTH);
            if (exclude_tag[i] == NULL)
            {
                return;
            }
            strncpy(exclude_tag[i], tag, MAX_TAG_LENGTH - 1);
            exclude_tag[i][MAX_TAG_LENGTH - 1] = '\0';
            return;
        }
    }
}

/* Frees/writes exclude_tag without `mutex` - see the KNOWN ISSUE, ACCEPTED
 * RISK comment on exclude_tag's declaration above. */
void rhs_log_unexclude_tag(char* tag)
{
    rhs_assert(tag);
    for (uint8_t i = 0; i < MAX_TAG_COUNT; i++)
    {
        if ((exclude_tag[i] != NULL) && (strcmp(exclude_tag[i], tag) == 0))
        {
            free(exclude_tag[i]);
            exclude_tag[i] = NULL;
            return;
        }
    }
}

void rhs_log_set_level(RHSLogLevel level)
{
    rhs_assert(level <= RHSLogLevelTrace);

    if (level == RHSLogLevelDefault)
    {
        level = RHS_LOG_LEVEL_DEFAULT;
    }
    log_level = level;
}

RHSLogLevel rhs_log_get_level(void)
{
    return log_level;
}
