#ifndef PACKLIB_H
#define PACKLIB_H

/*
 * Aggregate header: everything the library provides.
 * Include individual headers instead if you only need part of the API.
 */

#include "packlib/types.h"

#include "packlib/error.h"
#include "packlib/init.h"

#include "packlib/package.h"
#include "packlib/package/file.h"
#include "packlib/package/mem.h"
#include "packlib/module.h"

#include "packlib/metadata.h"
#include "packlib/metadata/version.h"
#include "packlib/metadata/arch.h"

#include "packlib/dependency.h"
#include "packlib/script.h"
#include "packlib/diff.h"

#include "packlib/content/dir.h"
#include "packlib/content/file.h"
#include "packlib/content/io.h"
#include "packlib/content/meta.h"
#include "packlib/content/tree.h"

#include "packlib/attr.h"

#include "packlib/install.h"
#include "packlib/transaction.h"

#endif /* PACKLIB_H */
