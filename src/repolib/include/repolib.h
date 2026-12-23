#ifndef REPOLIB_H
#define REPOLIB_H

/*
 * Aggregate header: everything the repository abstraction provides.
 * Include individual headers instead if you only need part of the API.
 */

#include "repolib/types.h"

#include "repolib/error.h"
#include "repolib/init.h"

#include "repolib/repository.h"
#include "repolib/repository/file.h"
#include "repolib/repository/mem.h"

#include "repolib/registry.h"
#include "repolib/dependency.h"
#include "repolib/graph.h"
#include "repolib/summary.h"
#include "repolib/render.h"
#include "repolib/bundle.h"
#include "repolib/storage.h"
#include "repolib/index.h"
#include "repolib/segment.h"

#endif /* REPOLIB_H */
