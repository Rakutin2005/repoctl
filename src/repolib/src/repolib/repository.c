#include "repolib/repository.h"
#include "repolib/registry.h"

#include "internal.h"

#include <stdlib.h>
#include <string.h>

int repolib_repository_create(const char *name, repolib_repository_t **out)
{
    repolib_repository_t *repository;

    if (!name || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    repository = (repolib_repository_t *)calloc(1, sizeof(*repository));
    if (!repository) {
        return REPOLIB_ERR_NOMEM;
    }
    repository->name = rp_strdup(name);
    if (!repository->name) {
        free(repository);
        return REPOLIB_ERR_NOMEM;
    }
    *out = repository;
    return REPOLIB_OK;
}

void repolib_repository_destroy(repolib_repository_t *repository)
{
    repolib_package_record_t *record;

    if (!repository) {
        return;
    }
    record = repository->records;
    while (record) {
        repolib_package_record_t *next = record->next;
        repolib_package_record_free(record);
        record = next;
    }
    rp_attrs_clear(repository);
    free(repository->attr_keys);
    free(repository->attr_values);
    free(repository->name);
    free(repository);
}

int repolib_repository_clone(const repolib_repository_t *source,
                             repolib_repository_t **out)
{
    repolib_repository_t *clone;
    repolib_package_record_t **tail;
    const repolib_package_record_t *record;
    int rc;

    if (!source || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    rc = repolib_repository_create(source->name ? source->name : "", &clone);
    if (rc != REPOLIB_OK) {
        return rc;
    }
    clone->parser = source->parser;
    if (rp_attrs_copy(source, clone) != REPOLIB_OK) {
        repolib_repository_destroy(clone);
        return REPOLIB_ERR_NOMEM;
    }

    tail = &clone->records;
    for (record = source->records; record; record = record->next) {
        repolib_package_record_t *copy;
        repolib_version_node_t **version_tail;
        const repolib_version_node_t *version;

        copy = (repolib_package_record_t *)calloc(1, sizeof(*copy));
        if (!copy) {
            repolib_repository_destroy(clone);
            return REPOLIB_ERR_NOMEM;
        }
        copy->name = rp_strdup(record->name ? record->name : "");
        if (!copy->name) {
            free(copy);
            repolib_repository_destroy(clone);
            return REPOLIB_ERR_NOMEM;
        }
        *tail = copy;
        tail = &copy->next;

        version_tail = &copy->head;
        for (version = record->head; version; version = version->next) {
            repolib_version_node_t *version_copy = rp_version_clone(version);
            if (!version_copy) {
                repolib_repository_destroy(clone);
                return REPOLIB_ERR_NOMEM;
            }
            *version_tail = version_copy;
            version_tail = &version_copy->next;
        }
    }
    *out = clone;
    return REPOLIB_OK;
}

int repolib_repository_set_name(repolib_repository_t *repository, const char *name)
{
    char *copy;

    if (!repository || !name) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    copy = rp_strdup(name);
    if (!copy) {
        return REPOLIB_ERR_NOMEM;
    }
    free(repository->name);
    repository->name = copy;
    return REPOLIB_OK;
}

int repolib_repository_name(const repolib_repository_t *repository, char **out)
{
    if (!repository || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = rp_strdup(repository->name ? repository->name : "");
    return *out ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
}

int repolib_repository_set_parser(repolib_repository_t *repository,
                                  const package_parser_t *parser)
{
    if (!repository) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    repository->parser = parser;
    return REPOLIB_OK;
}

const package_parser_t *repolib_repository_parser(
    const repolib_repository_t *repository)
{
    return repository ? repository->parser : NULL;
}

int repolib_repository_stats(const repolib_repository_t *repository,
                             size_t *records, size_t *versions,
                             size_t *dependencies)
{
    const repolib_package_record_t *record;
    size_t nrecords = 0;
    size_t nversions = 0;
    size_t ndeps = 0;

    if (!repository || !records || !versions || !dependencies) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    for (record = repository->records; record; record = record->next) {
        const repolib_version_node_t *version;

        nrecords++;
        for (version = record->head; version; version = version->next) {
            nversions++;
            if (version->package) {
                ndeps += version->package->ndeps;
            }
        }
    }
    *records = nrecords;
    *versions = nversions;
    *dependencies = ndeps;
    return REPOLIB_OK;
}

int repolib_repository_record_add(repolib_repository_t *repository,
                                  const char *name,
                                  repolib_package_record_t **out)
{
    repolib_package_record_t *record;

    if (!repository || !name || !*name || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (rp_record_find(repository, name)) {
        return REPOLIB_ERR_CONFLICT;
    }
    record = (repolib_package_record_t *)calloc(1, sizeof(*record));
    if (!record) {
        return REPOLIB_ERR_NOMEM;
    }
    record->name = rp_strdup(name);
    if (!record->name) {
        free(record);
        return REPOLIB_ERR_NOMEM;
    }
    record->next = repository->records;
    repository->records = record;
    *out = record;
    return REPOLIB_OK;
}

int repolib_repository_record_find(const repolib_repository_t *repository,
                                   const char *name,
                                   repolib_package_record_t **out)
{
    repolib_package_record_t *record;

    if (!repository || !name || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    record = rp_record_find(repository, name);
    if (!record) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    *out = record;
    return REPOLIB_OK;
}

int repolib_repository_record_remove(repolib_repository_t *repository,
                                     const char *name,
                                     repolib_package_record_t **out)
{
    repolib_package_record_t *record;
    repolib_package_record_t *previous = NULL;

    if (!repository || !name || !out) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    record = repository->records;
    while (record) {
        if (record->name && !strcmp(record->name, name)) {
            if (previous) {
                previous->next = record->next;
            } else {
                repository->records = record->next;
            }
            record->next = NULL;
            *out = record;
            return REPOLIB_OK;
        }
        previous = record;
        record = record->next;
    }
    return REPOLIB_ERR_NOT_FOUND;
}

int repolib_repository_records(const repolib_repository_t *repository,
                               repolib_package_record_t ***out, size_t *count)
{
    repolib_package_record_t **list;
    repolib_package_record_t *record;
    size_t total = 0;
    size_t index = 0;

    if (!repository || !out || !count) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;
    for (record = repository->records; record; record = record->next) {
        total++;
    }
    if (!total) {
        return REPOLIB_OK;
    }
    list = (repolib_package_record_t **)malloc(total * sizeof(*list));
    if (!list) {
        return REPOLIB_ERR_NOMEM;
    }
    for (record = repository->records; record; record = record->next) {
        list[index++] = record;
    }
    *out = list;
    *count = total;
    return REPOLIB_OK;
}

void repolib_repository_records_free(repolib_package_record_t **records)
{
    free(records);
}

void repolib_package_record_free(repolib_package_record_t *record)
{
    repolib_version_node_t *version;

    if (!record) {
        return;
    }
    version = record->head;
    while (version) {
        repolib_version_node_t *next = version->next;
        repolib_version_node_free(version);
        version = next;
    }
    free(record->name);
    free(record);
}

void repolib_string_free(char *text)
{
    free(text);
}

/* ------------------------------------------------------------------ */
/* repository attributes                                               */
/* ------------------------------------------------------------------ */

void rp_attrs_clear(repolib_repository_t *repository)
{
    size_t i;

    if (!repository) {
        return;
    }
    for (i = 0; i < repository->nattrs; i++) {
        free(repository->attr_keys[i]);
        free(repository->attr_values[i]);
    }
    repository->nattrs = 0;
}

static int rp_attr_append(repolib_repository_t *repository, const char *key,
                          const char *value)
{
    char *k;
    char *v;

    if (repository->nattrs == repository->cap_attrs) {
        size_t cap = repository->cap_attrs;
        void *pk = rp_grow(repository->attr_keys, &cap, repository->nattrs + 1,
                           sizeof(char *));
        size_t cap2 = repository->cap_attrs;
        void *pv;

        if (!pk) {
            return REPOLIB_ERR_NOMEM;
        }
        repository->attr_keys = (char **)pk;
        pv = rp_grow(repository->attr_values, &cap2, repository->nattrs + 1,
                     sizeof(char *));
        if (!pv) {
            return REPOLIB_ERR_NOMEM;
        }
        repository->attr_values = (char **)pv;
        repository->cap_attrs = cap < cap2 ? cap : cap2;
    }
    k = rp_strdup(key);
    v = rp_strdup(value ? value : "");
    if (!k || !v) {
        free(k);
        free(v);
        return REPOLIB_ERR_NOMEM;
    }
    repository->attr_keys[repository->nattrs] = k;
    repository->attr_values[repository->nattrs] = v;
    repository->nattrs++;
    return REPOLIB_OK;
}

int rp_attrs_copy(const repolib_repository_t *source, repolib_repository_t *target)
{
    size_t i;

    for (i = 0; i < source->nattrs; i++) {
        int rc = rp_attr_append(target, source->attr_keys[i], source->attr_values[i]);
        if (rc != REPOLIB_OK) {
            return rc;
        }
    }
    return REPOLIB_OK;
}

int repolib_repository_attr_add(repolib_repository_t *repository, const char *key,
                                const char *value)
{
    if (!repository || !key || !*key) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    return rp_attr_append(repository, key, value);
}

int repolib_repository_attr_set(repolib_repository_t *repository, const char *key,
                                const char *value)
{
    size_t i = 0;

    if (!repository || !key || !*key) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    while (i < repository->nattrs) {
        if (!strcmp(repository->attr_keys[i], key)) {
            free(repository->attr_keys[i]);
            free(repository->attr_values[i]);
            memmove(&repository->attr_keys[i], &repository->attr_keys[i + 1],
                    (repository->nattrs - i - 1) * sizeof(char *));
            memmove(&repository->attr_values[i], &repository->attr_values[i + 1],
                    (repository->nattrs - i - 1) * sizeof(char *));
            repository->nattrs--;
        } else {
            i++;
        }
    }
    return rp_attr_append(repository, key, value);
}

const char *repolib_repository_attr_nth(const repolib_repository_t *repository,
                                        const char *key, size_t n)
{
    size_t i;

    if (!repository || !key) {
        return NULL;
    }
    for (i = 0; i < repository->nattrs; i++) {
        if (!strcmp(repository->attr_keys[i], key)) {
            if (!n) {
                return repository->attr_values[i];
            }
            n--;
        }
    }
    return NULL;
}

const char *repolib_repository_attr_get(const repolib_repository_t *repository,
                                        const char *key)
{
    return repolib_repository_attr_nth(repository, key, 0);
}

size_t repolib_repository_attr_total(const repolib_repository_t *repository)
{
    return repository ? repository->nattrs : 0;
}

int repolib_repository_attr_at(const repolib_repository_t *repository, size_t index,
                               const char **key, const char **value)
{
    if (!repository || index >= repository->nattrs) {
        return REPOLIB_ERR_NOT_FOUND;
    }
    if (key) {
        *key = repository->attr_keys[index];
    }
    if (value) {
        *value = repository->attr_values[index];
    }
    return REPOLIB_OK;
}
