#ifndef PACKLIB_TRANSACTION_H
#define PACKLIB_TRANSACTION_H

#include "packlib/types.h"

int packlib_transaction_create(packlib_transaction_t *transaction);
void packlib_transaction_destroy(packlib_transaction_t *transaction);
int packlib_transaction_add(packlib_transaction_t *transaction, const package_t *package);
int packlib_transaction_commit(packlib_transaction_t *transaction, package_install_dst_t dst);

#endif /* PACKLIB_TRANSACTION_H */
