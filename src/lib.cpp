module lipng;
import :chunks;
import :decoder;
import :reductions;
import :scanlines;

using namespace rstd::prelude;

namespace lipng
{
namespace
{
auto copy_input(slice<u8> input) -> PngResult<Vec<u8>> {
    Vec<u8> bytes;
    if (bytes.try_reserve_exact(input.len()).is_err()) return Err(Error::Allocation());
    bytes.extend_from_slice(input);
    return Ok(rstd::move(bytes));
}

auto try_filters(const Image& image, licompto::Compression compression, usize bound, Vec<u8>& best)
    -> PngResult<empty> {
    for (auto filter : { Filter::Adaptive,
                         Filter::None,
                         Filter::Sub,
                         Filter::Up,
                         Filter::Average,
                         Filter::Paeth }) {
        auto maximum = best.is_empty() ? bound : best.len() - usize(1);
        auto encoded = encode(
            image, { .filter = filter, .compression = compression, .max_output_bytes = maximum });
        if (encoded.is_err()) {
            auto error = encoded.unwrap_err();
            if (error.is_LimitExceeded()) continue;
            return Err(rstd::move(error));
        }
        best = encoded.unwrap();
    }
    return Ok(empty {});
}

auto try_layouts(Image&            image,
                 OptimizeOptions   options,
                 Option<Interlace> requested,
                 usize             bound,
                 Vec<u8>&          best) -> PngResult<empty> {
    auto original = image.header.interlace;
    auto evaluate = [&](Interlace interlace) -> PngResult<empty> {
        if (interlace != original) {
            auto header      = image.header;
            header.interlace = interlace;
            auto layout      = make_layout(header, options.limits.max_image_bytes);
            if (layout.is_err()) {
                auto error = layout.unwrap_err();
                if (error.is_LimitExceeded()) return Ok(empty {});
                return Err(rstd::move(error));
            }
        }
        image.header.interlace = interlace;
        auto result            = try_filters(image, options.compression, bound, best);
        image.header.interlace = original;
        return result;
    };
    if (requested.is_some()) return evaluate(*requested);
    auto baseline = evaluate(original);
    if (baseline.is_err() || options.interlace != InterlacePolicy::Auto || ! options.reduce ||
        original == Interlace::None)
        return baseline;
    return evaluate(Interlace::None);
}
} // namespace

auto optimize(slice<u8> input, OptimizeOptions options) -> PngResult<Vec<u8>> {
    Option<Interlace> requested;
    switch (options.interlace) {
    case InterlacePolicy::Auto:
    case InterlacePolicy::Preserve: break;
    case InterlacePolicy::NonInterlaced: requested = Some(Interlace::None); break;
    case InterlacePolicy::Adam7: requested = Some(Interlace::Adam7); break;
    default: return Err(Error::InvalidData());
    }
    auto opened = Decoder::open(input, options.limits);
    if (opened.is_err()) return Err(opened.unwrap_err());
    auto decoder = opened.unwrap();
    if (decoder.is_animated()) return copy_input(input);

    auto decoded = rstd::move(decoder).decode();
    if (decoded.is_err()) return Err(decoded.unwrap_err());
    auto image                  = decoded.unwrap();
    auto layout_change_required = requested.is_some() && *requested != image.header.interlace;
    if (! can_rewrite(image)) {
        if (layout_change_required) return Err(Error::UnsupportedChunk());
        return copy_input(input);
    }

    Vec<u8> best;
    auto    bound    = layout_change_required ? usize(~rstd::size_t(0)) : input.len() - usize(1);
    auto    evaluate = [&](Image& candidate) -> PngResult<empty> {
        return try_layouts(candidate, options, requested, bound, best);
    };
    auto filtered = evaluate(image);
    if (filtered.is_err()) return Err(filtered.unwrap_err());
    if (options.reduce) {
        auto reduced =
            try_reductions(image,
                           options.limits.max_image_bytes,
                           { &evaluate, [](void* context, Image& candidate) {
                                return (*static_cast<decltype(evaluate)*>(context))(candidate);
                            } });
        if (reduced.is_err()) return Err(reduced.unwrap_err());
    }
    if (! best.is_empty()) return Ok(rstd::move(best));
    if (layout_change_required) return Err(Error::LimitExceeded());
    return copy_input(input);
}
} // namespace lipng
