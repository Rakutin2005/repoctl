#include "repoctl_mc.h"

#include "packlib/metadata/arch.h"
#include "packlib/metadata/version.h"
#include "repolib/graph.h"
#include "repolib/registry.h"
#include "repolib/repository.h"
#include "repolib/summary.h"

#include <stdlib.h>
#include <string.h>

typedef struct mc_reg {
    mc_buf_t *b;
    const char *last;
} mc_reg_t;

static int mc_reg_visit(void *ctx, const package_t *p)
{
    mc_reg_t *r = (mc_reg_t *)ctx;
    char *evr = mc_evr(&p->version);
    const char *loc = NULL;
    size_t i;

    for (i = 0; i < p->nattrs; i++) {
        if (!strcmp(p->attrs[i].key, "location")) {
            loc = p->attrs[i].value;
            break;
        }
    }
    mc_buf_printf(r->b, "%s\t%s\t%s\t%s\n", p->name ? p->name : "",
                  evr ? evr : "", packlib_arch_str(p->arch), loc ? loc : "-");
    free(evr);
    return 0;
}

int mc_render_registry(const repolib_repository_t *repository, const char *target,
                       size_t *size, char **data)
{
    mc_buf_t b;
    mc_reg_t r;
    char *name = NULL;

    (void)target;
    if (!repository || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    mc_buf_init(&b);
    repolib_repository_name(repository, &name);
    mc_buf_printf(&b, "# repository %s\n# name\tversion\tarch\tlocation\n",
                  name ? name : "");
    repolib_string_free(name);
    r.b = &b;
    r.last = NULL;
    mc_repo_each(repository, mc_reg_visit, &r);
    *data = mc_buf_take(&b, size);
    return *data ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
}

int mc_render_graph(const repolib_dependency_graph_t *graph, const char *target,
                    size_t *size, char **data)
{
    repolib_package_record_t **nodes = NULL;
    size_t count = 0;
    size_t i;
    int dot = !target || !*target || !strcmp(target, "dot");
    mc_buf_t b;

    if (!graph || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    if (repolib_graph_nodes(graph, &nodes, &count) != REPOLIB_OK) {
        return REPOLIB_ERR_NOMEM;
    }
    mc_buf_init(&b);
    if (dot) {
        mc_buf_puts(&b, "digraph repository {\n  rankdir=LR;\n  node [shape=box];\n");
    }
    for (i = 0; i < count; i++) {
        repolib_package_record_t **deps = NULL;
        size_t ndeps = 0;
        size_t j;

        if (dot) {
            mc_buf_puts(&b, "  ");
            mc_buf_json(&b, nodes[i]->name);
            mc_buf_puts(&b, ";\n");
        }
        if (repolib_graph_dependencies(graph, nodes[i]->name, &deps, &ndeps) != REPOLIB_OK) {
            continue;
        }
        for (j = 0; j < ndeps; j++) {
            if (dot) {
                mc_buf_puts(&b, "  ");
                mc_buf_json(&b, nodes[i]->name);
                mc_buf_puts(&b, " -> ");
                mc_buf_json(&b, deps[j]->name);
                mc_buf_puts(&b, ";\n");
            } else {
                mc_buf_printf(&b, "%s -> %s\n", nodes[i]->name, deps[j]->name);
            }
        }
        repolib_graph_records_free(deps);
    }
    if (dot) {
        mc_buf_puts(&b, "}\n");
    }
    repolib_graph_nodes_free(nodes);
    *data = mc_buf_take(&b, size);
    return *data ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
}

int mc_render_summary(const repolib_summary_t *summary, const char *target,
                      size_t *size, char **data)
{
    size_t records = 0;
    size_t versions = 0;
    size_t deps = 0;
    size_t missing = 0;
    package_architecture_t *arches = NULL;
    size_t narches = 0;
    repolib_package_record_t **miss = NULL;
    size_t nmiss = 0;
    int cycles = 0;
    size_t i;
    mc_buf_t b;

    (void)target;
    if (!summary || !size || !data) {
        return REPOLIB_ERR_INVALID_ARG;
    }
    repolib_summary_counts(summary, &records, &versions, &deps, &missing);
    repolib_summary_has_cycles(summary, &cycles);
    mc_buf_init(&b);
    mc_buf_printf(&b, "packages: %zu\nversions: %zu\ndependencies: %zu\n"
                      "missing: %zu\ncycles: %s\narchitectures:",
                  records, versions, deps, missing, cycles ? "yes" : "no");
    if (repolib_summary_architectures(summary, &arches, &narches) == REPOLIB_OK) {
        for (i = 0; i < narches; i++) {
            mc_buf_printf(&b, " %s", packlib_arch_str(arches[i]));
        }
        repolib_summary_architectures_free(arches);
    }
    mc_buf_puts(&b, "\n");
    if (repolib_summary_missing(summary, &miss, &nmiss) == REPOLIB_OK) {
        if (nmiss) {
            mc_buf_puts(&b, "with-missing-dependencies:");
            for (i = 0; i < nmiss; i++) {
                mc_buf_printf(&b, " %s", miss[i]->name);
            }
            mc_buf_puts(&b, "\n");
        }
        repolib_summary_missing_free(miss);
    }
    *data = mc_buf_take(&b, size);
    return *data ? REPOLIB_OK : REPOLIB_ERR_NOMEM;
}
