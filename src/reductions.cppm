module lipng:reductions;
import :types;

using namespace rstd::prelude;

namespace lipng
{
using ReductionFunction = rstd::FnMut<PngResult<empty>(Image&)>;
using EvaluateReduction = mut_ref<dyn<ReductionFunction>>;

auto try_reductions(const Image& image, usize maximum, EvaluateReduction evaluate)
    -> PngResult<empty>;
} // namespace lipng
