// Cross-fades: the arguments of a computed cross-fade() and their percentages.

#include "css/src/css_cross_fade.h"

#include "pr/float.h"

#include "css/src/css_keyword.h"
#include "css/src/css_math.h"
#include "css/src/css_unit.h"

namespace pr_impl {

bool cssCrossFadeArguments(CssValueRun run, RawArray<CssCrossFadeArgument>& out) {
    if (run.count == 0 || run.values[0].next != run.count || !cssValueIsFunction(run.values, PrCssKeyword_CrossFade))
        return false;
    for (uint32_t begin = 1; begin < run.count;) {
        uint32_t comma = begin;
        while (comma < run.count && !cssValueIsLiteral(&run.values[comma], ','))
            comma += run.values[comma].next;
        CssCrossFadeArgument argument{.image = CssValueRun{run.values, 0, run.text}, .percentage = -1};
        for (uint32_t i = begin; i < comma; i += run.values[i].next) {
            double percent = 0;
            bool numeric = run.values[i].kind == PrCssValueKind_Percentage || run.values[i].kind == PrCssValueKind_Math;
            if (numeric && cssMathTo(run, i, PrCssUnit_Percent, &percent))
                argument.percentage = prF64Clamp(percent, 0, 100);
            else
                argument.image = cssValueSubtree(run, i);
        }
        out.push(argument);
        begin = comma + 1;
    }
    return true;
}

void cssCrossFadeResolveOmitted(RawArray<CssCrossFadeArgument>& arguments) {
    double specified = 0;
    uint32_t omitted = 0;
    for (const CssCrossFadeArgument& argument : arguments) {
        if (argument.percentage < 0)
            ++omitted;
        else
            specified += argument.percentage;
    }
    double share = omitted != 0 ? prF64Max(100 - specified, 0) / omitted : 0;
    for (CssCrossFadeArgument& argument : arguments) {
        if (argument.percentage < 0)
            argument.percentage = share;
    }
}

void cssCrossFadeNormalize(RawArray<CssCrossFadeArgument>& arguments) {
    cssCrossFadeResolveOmitted(arguments);
    double total = 0;
    for (const CssCrossFadeArgument& argument : arguments)
        total += argument.percentage;
    if (total > 100) {
        for (CssCrossFadeArgument& argument : arguments)
            argument.percentage *= 100 / total;
    }
}

} // namespace pr_impl
