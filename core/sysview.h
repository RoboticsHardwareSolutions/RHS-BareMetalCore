#pragma once

#ifdef RHS_SYSVIEW

void rhs_sysview_init(void);

#else

static inline void rhs_sysview_init(void)
{
}

#endif
