module lipng;
import :chunks;
import :decoder;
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

auto try_filters(const Image&          image,
                 licompto::Compression compression,
                 usize                 original_size,
                 Vec<u8>&              best) -> PngResult<empty> {
    for (auto filter : { Filter::Adaptive,
                         Filter::None,
                         Filter::Sub,
                         Filter::Up,
                         Filter::Average,
                         Filter::Paeth }) {
        auto bound   = (best.is_empty() ? original_size : best.len()) - usize(1);
        auto encoded = encode(
            image, { .filter = filter, .compression = compression, .max_output_bytes = bound });
        if (encoded.is_err()) {
            auto error = encoded.unwrap_err();
            if (error.is_LimitExceeded()) continue;
            return Err(rstd::move(error));
        }
        best = encoded.unwrap();
    }
    return Ok(empty {});
}

auto has_opaque_alpha(const Image& image) -> bool {
    auto color = image.header.color_type;
    if (color != ColorType::GrayscaleAlpha && color != ColorType::Rgba) return false;
    auto sample_bytes = usize(image.header.bit_depth.to_primitive() / 8);
    auto pixel_bytes  = usize(color == ColorType::Rgba ? 4 : 2) * sample_bytes;
    auto pixels       = image.pixels.as_slice();
    for (auto offset = pixel_bytes - sample_bytes; offset < pixels.len(); offset += pixel_bytes) {
        for (usize index {}; index < sample_bytes; ++index) {
            if (pixels[offset + index] != u8(255)) return false;
        }
    }
    return true;
}

auto fits_eight_bits(u16 sample) -> bool {
    auto value = sample.to_primitive();
    return (value >> 8) == (value & 255u);
}

auto can_reduce_precision(const Image& image) -> bool {
    if (image.header.bit_depth != u8(16)) return false;
    if (image.transparent_color.is_some()) {
        const auto& key = *image.transparent_color;
        if (! fits_eight_bits(key.red)) return false;
        if (image.header.color_type == ColorType::Rgb &&
            (! fits_eight_bits(key.green) || ! fits_eight_bits(key.blue)))
            return false;
    }
    auto pixels = image.pixels.as_slice();
    for (usize offset {}; offset < pixels.len(); offset += usize(2)) {
        if (pixels[offset] != pixels[offset + usize(1)]) return false;
    }
    return true;
}

auto copy_palette(const Image& source, Image& target) -> PngResult<empty> {
    if (target.palette.try_reserve_exact(source.palette.len()).is_err() ||
        target.palette_alpha.try_reserve_exact(source.palette_alpha.len()).is_err())
        return Err(Error::Allocation());
    for (const auto& color : source.palette) target.palette.push(Rgb8(color));
    target.palette_alpha.extend_from_slice(source.palette_alpha.as_slice());
    return Ok(empty {});
}

auto reduce_direct(const Image& image, bool remove_alpha, bool reduce_precision)
    -> PngResult<Image> {
    Image candidate;
    candidate.header  = image.header;
    auto sample_bytes = usize(image.header.bit_depth.to_primitive() / 8);
    auto input_group  = sample_bytes;
    auto kept_bytes   = sample_bytes;
    if (remove_alpha) {
        auto rgba = image.header.color_type == ColorType::Rgba;
        input_group *= usize(rgba ? 4 : 2);
        kept_bytes                  = input_group - sample_bytes;
        candidate.header.color_type = rgba ? ColorType::Rgb : ColorType::Grayscale;
    }
    if (image.transparent_color.is_some()) {
        auto key = *image.transparent_color;
        if (reduce_precision) {
            key.red   = u16(key.red.to_primitive() >> 8);
            key.green = u16(key.green.to_primitive() >> 8);
            key.blue  = u16(key.blue.to_primitive() >> 8);
        }
        candidate.transparent_color = Some(rstd::move(key));
    }
    auto copied = copy_palette(image, candidate);
    if (copied.is_err()) return Err(copied.unwrap_err());

    if (reduce_precision) candidate.header.bit_depth = u8(8);
    auto step        = usize(reduce_precision ? 2 : 1);
    auto groups      = image.pixels.len() / input_group;
    auto output_size = groups * (kept_bytes / step);
    if (candidate.pixels.try_reserve_exact(output_size).is_err()) return Err(Error::Allocation());
    auto pixels = image.pixels.as_slice();
    for (usize offset {}; offset < pixels.len(); offset += input_group) {
        for (usize index {}; index < kept_bytes; index += step) {
            candidate.pixels.push(pixels[offset + index]);
        }
    }
    return Ok(rstd::move(candidate));
}

auto indexed_bit_depth(usize colors) -> unsigned {
    if (colors <= usize(2)) return 1;
    if (colors <= usize(4)) return 2;
    if (colors <= usize(16)) return 4;
    return 8;
}

auto reduce_indices(const Image& image, unsigned depth, usize maximum) -> PngResult<Image> {
    Image candidate;
    candidate.header           = image.header;
    candidate.header.bit_depth = u8(static_cast<rstd::uint8_t>(depth));
    auto copied                = copy_palette(image, candidate);
    if (copied.is_err()) return Err(copied.unwrap_err());

    auto old_layout = make_layout(image.header, maximum);
    if (old_layout.is_err()) return Err(old_layout.unwrap_err());
    auto new_layout = make_layout(candidate.header, maximum);
    if (new_layout.is_err()) return Err(new_layout.unwrap_err());
    auto source = old_layout.unwrap();
    auto target = new_layout.unwrap();
    if (candidate.pixels.try_reserve_exact(target.pixel_bytes).is_err())
        return Err(Error::Allocation());
    candidate.pixels.resize(target.pixel_bytes, u8());
    auto width     = image.header.width.to_primitive();
    auto height    = image.header.height.to_primitive();
    auto old_depth = image.header.bit_depth.to_primitive();
    auto input     = image.pixels.as_slice().as_raw_ptr();
    auto output    = candidate.pixels.as_mut_slice().as_raw_ptr();
    for (rstd::size_t y = 0; y < height; ++y) {
        auto input_row  = input + y * source.row_bytes.to_primitive();
        auto output_row = output + y * target.row_bytes.to_primitive();
        for (rstd::size_t x = 0; x < width; ++x) {
            set_packed_sample(output_row, x, depth, packed_sample(input_row, x, old_depth));
        }
    }
    return Ok(rstd::move(candidate));
}

auto try_reductions(const Image& image, OptimizeOptions options, usize original_size, Vec<u8>& best)
    -> PngResult<empty> {
    // Some ancillary chunks describe the original color type or depth.
    if (! image.ancillary.is_empty()) return Ok(empty {});
    auto trial = [&](PngResult<Image> result) -> PngResult<empty> {
        if (result.is_err()) return Err(result.unwrap_err());
        auto candidate = result.unwrap();
        return try_filters(candidate, options.compression, original_size, best);
    };
    if (image.header.color_type == ColorType::Indexed) {
        auto depth = indexed_bit_depth(image.palette.len());
        if (depth >= image.header.bit_depth.to_primitive()) return Ok(empty {});
        return trial(reduce_indices(image, depth, options.limits.max_image_bytes));
    }

    auto remove_alpha     = has_opaque_alpha(image);
    auto reduce_precision = can_reduce_precision(image);
    if (remove_alpha && reduce_precision) {
        auto combined = trial(reduce_direct(image, true, true));
        if (combined.is_err()) return Err(combined.unwrap_err());
    }
    if (remove_alpha) {
        auto alpha = trial(reduce_direct(image, true, false));
        if (alpha.is_err()) return Err(alpha.unwrap_err());
    }
    if (reduce_precision) return trial(reduce_direct(image, false, true));
    return Ok(empty {});
}
} // namespace

auto optimize(slice<u8> input, OptimizeOptions options) -> PngResult<Vec<u8>> {
    auto opened = Decoder::open(input, options.limits);
    if (opened.is_err()) return Err(opened.unwrap_err());
    auto decoder = opened.unwrap();
    if (decoder.is_animated()) return copy_input(input);

    auto decoded = rstd::move(decoder).decode();
    if (decoded.is_err()) return Err(decoded.unwrap_err());
    auto image = decoded.unwrap();
    if (! can_rewrite(image)) return copy_input(input);

    Vec<u8> best;
    auto    filtered = try_filters(image, options.compression, input.len(), best);
    if (filtered.is_err()) return Err(filtered.unwrap_err());
    if (options.reduce) {
        auto reduced = try_reductions(image, options, input.len(), best);
        if (reduced.is_err()) return Err(reduced.unwrap_err());
    }
    if (best.is_empty()) return copy_input(input);
    return Ok(rstd::move(best));
}
} // namespace lipng
