module lipng;
import :chunks;
import :scanlines;

using namespace rstd::prelude;

namespace lipng
{
namespace
{
auto read_background(const Image& image, slice<u8> data, ReductionMetadata& metadata) noexcept
    -> bool {
    if (image.header.color_type == ColorType::Indexed) {
        if (data.len() != usize(1)) return false;
        auto index = usize(data[usize(0)].to_primitive());
        if (index >= image.palette.len()) return false;
        metadata.background_index = Some(rstd::move(index));
        return true;
    }
    auto gray = is_grayscale(image.header.color_type);
    if (data.len() != usize(gray ? 2 : 6)) return false;
    auto depth = image.header.bit_depth.to_primitive();
    auto max   = sample_max(depth);
    auto scale = sample_scale(depth);
    auto r     = read_u16(data, usize(0)).to_primitive();
    auto g     = gray ? r : read_u16(data, usize(2)).to_primitive();
    auto b     = gray ? r : read_u16(data, usize(4)).to_primitive();
    if (r > max || g > max || b > max) return false;
    metadata.background = Some(TransparentColor { u16(r * scale), u16(g * scale), u16(b * scale) });
    return true;
}

auto write_background(Chunk&                   chunk,
                      const Image&             output,
                      const ReductionMetadata& metadata,
                      slice<u8>                palette_map) -> bool {
    auto color = output.header.color_type;
    if (metadata.background_index.is_some()) {
        auto index = *metadata.background_index;
        if (color != ColorType::Indexed || index >= palette_map.len()) return false;
        chunk.data.push(palette_map[index]);
        return true;
    }
    if (metadata.background.is_none()) return false;
    const auto& bg = *metadata.background;
    auto        r  = unsigned(bg.red.to_primitive());
    auto        g  = unsigned(bg.green.to_primitive());
    auto        b  = unsigned(bg.blue.to_primitive());
    auto        scale =
        sample_scale(color == ColorType::Indexed ? 8 : output.header.bit_depth.to_primitive());
    if (r % scale || g % scale || b % scale) return false;
    r /= scale;
    g /= scale;
    b /= scale;
    if (color == ColorType::Indexed) {
        for (usize i {}; i < output.palette.len(); ++i) {
            const auto& entry = output.palette[i];
            if (entry.red != u8(r) || entry.green != u8(g) || entry.blue != u8(b)) continue;
            chunk.data.push(u8(i.to_primitive()));
            chunk.location = ChunkLocation::BeforeData;
            return true;
        }
        return false;
    }
    if (is_grayscale(color) && (r != g || r != b)) return false;
    put_u16(chunk.data, u16(r));
    if (! is_grayscale(color)) {
        put_u16(chunk.data, u16(g));
        put_u16(chunk.data, u16(b));
    }
    return true;
}

auto write_significant_bits(PngBuffer<u8>& output, slice<u8> data, Header from, Header to) -> bool {
    auto was_gray    = is_grayscale(from.color_type);
    auto is_gray     = is_grayscale(to.color_type);
    auto had_alpha   = has_alpha(from.color_type);
    auto keeps_alpha = has_alpha(to.color_type);
    auto colors      = usize(was_gray ? 1 : 3);
    if (data.len() != colors + usize(had_alpha ? 1 : 0)) return false;
    auto depth = u8(to.color_type == ColorType::Indexed ? 8 : to.bit_depth.to_primitive());
    for (usize i {}; i < colors; ++i) {
        auto value = data[i];
        if (value == u8(0) || value > depth || (is_gray && value != data[usize(0)])) return false;
        if (! is_gray || i == usize(0)) output.push(u8(value));
    }
    if (had_alpha) {
        auto value = data[colors];
        if (value == u8(0) || value > from.bit_depth) return false;
        if (keeps_alpha) {
            if (value > depth) return false;
            output.push(u8(value));
        } else if (to.color_type == ColorType::Indexed && value != u8(8)) {
            // Palette alpha has no sBIT field for a custom alpha precision.
            return false;
        }
    }
    return true;
}

auto write_histogram(PngBuffer<u8>& output, slice<u8> data, slice<u8> palette_map, usize count)
    -> bool {
    if (palette_map.len() != count || data.len() != count * usize(2)) return false;
    output.resize(data.len(), u8());
    for (usize i {}; i < count; ++i) {
        auto to               = usize(palette_map[i].to_primitive()) * usize(2);
        auto from             = i * usize(2);
        output[to]            = data[from];
        output[to + usize(1)] = data[from + usize(1)];
    }
    return true;
}
} // namespace

auto reduction_metadata(const Image& image) noexcept -> ReductionMetadata {
    ReductionMetadata metadata;
    for (const auto& chunk : image.ancillary) {
        switch (read_u32(chunk.type.as_slice(), usize())) {
        case tag("hIST"): metadata.histogram = true; break;
        case tag("bKGD"):
            metadata.valid_background = read_background(image, chunk.data.as_slice(), metadata);
            break;
        default: break;
        }
    }
    return metadata;
}

auto copy_reduction_chunks(const Image&             source,
                           Image&                   output,
                           const ReductionMetadata& metadata,
                           slice<u8>                palette_map) -> PngResult<bool> {
    if (! metadata.valid_background) return Ok(false);
    auto from         = source.header;
    auto to           = output.header;
    auto gray_changed = is_grayscale(from.color_type) != is_grayscale(to.color_type);
    auto representation_changed =
        from.color_type != to.color_type || from.bit_depth != to.bit_depth;
    if (output.ancillary.try_reserve_exact(source.ancillary.len()).is_err())
        return Err(Error::Allocation());
    for (const auto& chunk : source.ancillary) {
        auto kind = read_u32(chunk.type.as_slice(), usize());
        if (gray_changed && (kind == tag("iCCP") || kind == tag("sRGB") || kind == tag("cICP")))
            return Ok(false);
        Chunk copy { chunk.type, {}, chunk.location };
        auto  data = chunk.data.as_slice();
        if (kind == tag("bKGD") && (representation_changed || ! palette_map.is_empty())) {
            if (copy.data.try_reserve_exact(usize(6)).is_err()) return Err(Error::Allocation());
            if (! write_background(copy, output, metadata, palette_map)) return Ok(false);
        } else if (kind == tag("sBIT") && representation_changed &&
                   from.color_type != ColorType::Indexed) {
            if (copy.data.try_reserve_exact(usize(4)).is_err()) return Err(Error::Allocation());
            if (! write_significant_bits(copy.data, data, from, to)) return Ok(false);
        } else if (kind == tag("hIST") && ! palette_map.is_empty()) {
            if (copy.data.try_reserve_exact(data.len()).is_err()) return Err(Error::Allocation());
            if (! write_histogram(copy.data, data, palette_map, output.palette.len()))
                return Ok(false);
        } else {
            if (copy.data.try_reserve_exact(data.len()).is_err()) return Err(Error::Allocation());
            copy.data.extend_from_slice(data);
        }
        output.ancillary.push(rstd::move(copy));
    }
    return Ok(true);
}
} // namespace lipng
