#ifndef REPOLIB_INIT_H
#define REPOLIB_INIT_H

#include "repolib/types.h"

/* Reserved no-ops: included for symmetry with packlib, they keep no state. */
int repolib_init(void);
void repolib_shutdown(void);

#endif /* REPOLIB_INIT_H */
