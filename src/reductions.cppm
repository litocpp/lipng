module lipng:reductions;
import :types;

using namespace rstd::prelude;

namespace lipng
{
struct EvaluateReduction {
    void* context;
    auto (*apply)(void*, Image&) -> PngResult<empty>;

    auto operator()(Image& image) const -> PngResult<empty> { return apply(context, image); }
};

auto try_reductions(const Image& image, usize maximum, EvaluateReduction evaluate)
    -> PngResult<empty>;
} // namespace lipng
