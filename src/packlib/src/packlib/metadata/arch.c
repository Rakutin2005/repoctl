#include "packlib/metadata/arch.h"

#include "../model.h"

const char *packlib_arch_str(package_architecture_t arch)
{
    return pk_arch_name(arch);
}

package_architecture_t packlib_arch_parse(const char *text)
{
    return pk_arch_value(text);
}
