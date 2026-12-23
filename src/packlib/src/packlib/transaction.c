#include "packlib/transaction.h"

#include "model.h"

#include <stdlib.h>
#include <string.h>

int packlib_transaction_create(packlib_transaction_t *transaction)
{
    if (!transaction) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    memset(transaction, 0, sizeof(*transaction));
    return PACKLIB_OK;
}

void packlib_transaction_destroy(packlib_transaction_t *transaction)
{
    if (!transaction) {
        return;
    }
    free(transaction->pkgs);
    memset(transaction, 0, sizeof(*transaction));
}

int packlib_transaction_add(packlib_transaction_t *transaction, const package_t *package)
{
    void *p;

    if (!transaction || !package) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    p = pk_grow((void *)transaction->pkgs, &transaction->cap,
                transaction->n + 1, sizeof(*transaction->pkgs));
    if (!p) {
        return PACKLIB_ERR_NOMEM;
    }
    transaction->pkgs = (const package_t **)p;
    transaction->pkgs[transaction->n++] = package;
    transaction->_parser = package->_parser;
    return PACKLIB_OK;
}

int packlib_transaction_commit(packlib_transaction_t *transaction,
                               package_install_dst_t dst)
{
    size_t i;
    int rc = PACKLIB_OK;

    if (!transaction) {
        return PACKLIB_ERR_INVALID_ARG;
    }
    if (!dst._parser) {
        dst._parser = transaction->_parser;
    }
    for (i = 0; i < transaction->n; i++) {
        rc = pk_install_files(transaction->pkgs[i], &dst, 0);
        if (rc != PACKLIB_OK) {
            return rc;
        }
    }
    return rc;
}
