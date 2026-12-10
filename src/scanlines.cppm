export module lipng:scanlines;
import :types;

using namespace rstd::prelude;

namespace lipng
{
struct Layout {
    usize    row_bytes;
    usize    pixel_bytes;
    usize    inflated_bytes;
    unsigned bits_per_pixel;
};

constexpr auto is_grayscale(ColorType color) noexcept -> bool {
    return color == ColorType::Grayscale || color == ColorType::GrayscaleAlpha;
}

constexpr auto has_alpha(ColorType color) noexcept -> bool {
    return color == ColorType::GrayscaleAlpha || color == ColorType::Rgba;
}

constexpr auto sample_max(unsigned depth) noexcept -> unsigned {
    return (1u << depth) - 1;
}

constexpr auto sample_scale(unsigned depth) noexcept -> unsigned {
    return 65535u / sample_max(depth);
}

auto packed_sample(slice<u8> row, rstd::size_t x, unsigned bits) noexcept -> unsigned {
    const unsigned per_byte = 8 / bits;
    const auto     shift    = static_cast<unsigned>(per_byte - 1 - x % per_byte) * bits;
    return (unsigned(row[usize(x / per_byte)].to_primitive()) >> shift) & ((1u << bits) - 1);
}

void set_packed_sample(mut_ref<u8[]> row, rstd::size_t x, unsigned bits, unsigned sample) noexcept {
    const unsigned per_byte = 8 / bits;
    const auto     shift    = static_cast<unsigned>(per_byte - 1 - x % per_byte) * bits;
    const auto     mask     = ((1u << bits) - 1) << shift;
    auto           value    = row[usize(x / per_byte)];
    value = u8((unsigned(value.get().to_primitive()) & ~mask) | ((sample << shift) & mask));
}

auto read_sample(slice<u8> row, rstd::size_t component, unsigned depth) noexcept -> unsigned {
    if (depth == 16)
        return (unsigned(row[usize(component * 2)].to_primitive()) << 8) |
               unsigned(row[usize(component * 2 + 1)].to_primitive());
    return packed_sample(row, component, depth);
}

void write_sample(mut_ref<u8[]> row,
                  rstd::size_t  component,
                  unsigned      depth,
                  unsigned      value) noexcept {
    if (depth == 16) {
        row[usize(component * 2)]     = u8(value >> 8);
        row[usize(component * 2 + 1)] = u8(value & 255);
    } else {
        set_packed_sample(row, component, depth, value);
    }
}

namespace
{
using rstd::size_t;
using rstd::uint64_t;

struct Pass {
    unsigned x, y, dx, dy;
};

constexpr array<Pass, 1> sequential { Pass { 0, 0, 1, 1 } };
constexpr array<Pass, 7> adam7 { Pass { 0, 0, 8, 8 }, Pass { 4, 0, 8, 8 }, Pass { 0, 4, 4, 8 },
                                 Pass { 2, 0, 4, 4 }, Pass { 0, 2, 2, 4 }, Pass { 1, 0, 2, 2 },
                                 Pass { 0, 1, 1, 2 } };

auto passes(Interlace interlace) -> slice<Pass> {
    return interlace == Interlace::None ? sequential.as_slice() : adam7.as_slice();
}

auto pass_extent(size_t full, unsigned first, unsigned stride) -> size_t {
    return full <= first ? 0 : 1 + (full - first - 1) / stride;
}

auto row_bytes_for(size_t width, unsigned bits) -> uint64_t {
    return (static_cast<uint64_t>(width) * bits + 7) / 8;
}

auto channels(ColorType type, unsigned depth) -> unsigned {
    switch (type) {
    case ColorType::Grayscale:
        return depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16 ? 1 : 0;
    case ColorType::Indexed: return depth == 1 || depth == 2 || depth == 4 || depth == 8 ? 1 : 0;
    case ColorType::GrayscaleAlpha: return depth == 8 || depth == 16 ? 2 : 0;
    case ColorType::Rgb: return depth == 8 || depth == 16 ? 3 : 0;
    case ColorType::Rgba: return depth == 8 || depth == 16 ? 4 : 0;
    }
    return 0;
}

void transfer_columns(slice<u8>     source,
                      mut_ref<u8[]> dest,
                      size_t        count,
                      unsigned      bits,
                      const Pass&   pass,
                      bool          gather) {
    size_t     source_x    = gather ? pass.x : 0;
    size_t     dest_x      = gather ? 0 : pass.x;
    const auto source_step = gather ? pass.dx : 1;
    const auto dest_step   = gather ? 1 : pass.dx;
    if (bits < 8) {
        if (gather)
            for (usize i {}; i < usize(row_bytes_for(count, bits)); ++i) dest[i] = u8();
        for (size_t i = 0; i < count; ++i, source_x += source_step, dest_x += dest_step) {
            set_packed_sample(dest, dest_x, bits, packed_sample(source, source_x, bits));
        }
        return;
    }
    const auto pixel_bytes = bits / 8;
    for (size_t i = 0; i < count; ++i, source_x += source_step, dest_x += dest_step) {
        for (unsigned channel_byte = 0; channel_byte < pixel_bytes; ++channel_byte) {
            dest[usize(dest_x * pixel_bytes + channel_byte)] =
                source[usize(source_x * pixel_bytes + channel_byte)];
        }
    }
}

auto absolute(int value) -> int {
    return value < 0 ? -value : value;
}

auto paeth(int left, int up, int top_left) -> unsigned {
    const auto estimate          = left + up - top_left;
    const auto left_distance     = absolute(estimate - left);
    const auto up_distance       = absolute(estimate - up);
    const auto top_left_distance = absolute(estimate - top_left);
    if (left_distance <= up_distance && left_distance <= top_left_distance) return left;
    return up_distance <= top_left_distance ? up : top_left;
}

auto predict(Filter filter, slice<u8> current, slice<u8> previous, usize i, usize pixel_bytes)
    -> unsigned {
    const auto left = i < pixel_bytes ? 0 : unsigned(current[i - pixel_bytes].to_primitive());
    const auto up   = previous.is_empty() ? 0 : unsigned(previous[i].to_primitive());
    switch (filter) {
    case Filter::Sub: return left;
    case Filter::Up: return up;
    case Filter::Average: return (left + up) / 2;
    case Filter::Paeth: {
        const auto top_left = ! previous.is_empty() && i >= pixel_bytes
                                  ? unsigned(previous[i - pixel_bytes].to_primitive())
                                  : 0;
        return paeth(left, up, top_left);
    }
    default: return 0;
    }
}

} // namespace

void filter_row(Filter        filter,
                slice<u8>     current,
                slice<u8>     previous,
                mut_ref<u8[]> dest,
                usize         pixel_bytes) {
    if (filter == Filter::None) {
        rstd::slice_::copy_from_slice(dest, current);
        return;
    }
    for (usize i {}; i < current.len(); ++i) {
        const auto residual = unsigned(current[i].to_primitive()) -
                              predict(filter, current, previous, i, pixel_bytes);
        dest[i]             = u8(residual & 255);
    }
}

namespace
{
auto score(slice<u8> residuals) -> uint64_t {
    uint64_t total = 0;
    for (const auto byte : residuals) {
        const auto value = unsigned(byte.to_primitive());
        total += value <= 128 ? value : 256 - value;
    }
    return total;
}
} // namespace

auto filter_adaptive(slice<u8>     current,
                     slice<u8>     previous,
                     mut_ref<u8[]> dest,
                     mut_ref<u8[]> trial,
                     usize         pixel_bytes) -> Filter {
    auto best = Filter::None;
    filter_row(best, current, previous, dest, pixel_bytes);
    auto             best_score = score(dest.as_ref());
    constexpr Filter choices[]  = { Filter::Sub, Filter::Up, Filter::Average, Filter::Paeth };
    for (auto candidate : choices) {
        filter_row(candidate, current, previous, trial, pixel_bytes);
        const auto trial_score = score(trial.as_ref());
        if (trial_score < best_score) {
            best       = candidate;
            best_score = trial_score;
            rstd::slice_::copy_from_slice(dest, trial.as_ref());
        }
    }
    return best;
}

auto size_buffer(auto& buffer, usize size) -> bool {
    if (buffer.try_reserve_exact(size).is_err()) return false;
    buffer.resize(size, u8());
    return true;
}

auto unfilter_row(Filter        filter,
                  slice<u8>     input,
                  mut_ref<u8[]> output,
                  slice<u8>     previous,
                  usize         pixel_bytes) -> PngResult<empty> {
    if (static_cast<unsigned>(filter) > static_cast<unsigned>(Filter::Paeth))
        return Err(Error::InvalidData());
    if (filter == Filter::None) {
        if (input.as_raw_ptr() != output.as_raw_ptr()) rstd::slice_::copy_from_slice(output, input);
    } else {
        for (usize i {}; i < input.len(); ++i) {
            const auto value = unsigned(input[i].to_primitive());
            output[i] =
                u8((value + predict(filter, output.as_ref(), previous, i, pixel_bytes)) & 255);
        }
    }
    return Ok(empty {});
}

auto make_layout(const Header& header, usize maximum) -> PngResult<Layout> {
    const auto width  = header.width.to_primitive();
    const auto height = header.height.to_primitive();
    const auto depth  = header.bit_depth.to_primitive();
    const auto count  = channels(header.color_type, depth);
    if (! width || ! height || width > 0x7fffffff || height > 0x7fffffff || ! count ||
        static_cast<unsigned>(header.interlace) > static_cast<unsigned>(Interlace::Adam7))
        return Err(Error::InvalidData());

    const auto max_size   = maximum.to_primitive();
    const auto pixel_bits = count * depth;
    const auto row_bytes  = row_bytes_for(width, pixel_bits);
    if (row_bytes > max_size / height) return Err(Error::LimitExceeded());
    size_t inflated_bytes = 0;
    for (const auto& pass : passes(header.interlace)) {
        const auto columns = pass_extent(width, pass.x, pass.dx);
        const auto rows    = pass_extent(height, pass.y, pass.dy);
        if (! columns || ! rows) continue;
        const auto filtered_bytes = row_bytes_for(columns, pixel_bits) + 1;
        if (filtered_bytes > (max_size - inflated_bytes) / rows) return Err(Error::LimitExceeded());
        inflated_bytes += static_cast<size_t>(filtered_bytes) * rows;
    }
    return Ok(
        Layout { usize(row_bytes), usize(row_bytes * height), usize(inflated_bytes), pixel_bits });
}

auto pack_scanlines(const Image& image, const Layout& layout, Filter filter) -> PngResult<Vec<u8>> {
    if (image.pixels.len() != layout.pixel_bytes ||
        static_cast<unsigned>(filter) > static_cast<unsigned>(Filter::Adaptive))
        return Err(Error::InvalidData());
    Vec<u8>           output;
    Vec<u8>           trial;
    array<Vec<u8>, 2> rows;
    if (! size_buffer(output, layout.inflated_bytes) ||
        (filter == Filter::Adaptive && ! size_buffer(trial, layout.row_bytes)) ||
        (image.header.interlace == Interlace::Adam7 &&
         (! size_buffer(rows[usize()], layout.row_bytes) ||
          ! size_buffer(rows[usize(1)], layout.row_bytes))))
        return Err(Error::Allocation());

    {
        const auto width       = image.header.width.to_primitive();
        const auto height      = image.header.height.to_primitive();
        const auto stride      = layout.row_bytes;
        const auto pixel_bytes = usize((layout.bits_per_pixel + 7) / 8);
        auto       encoded     = output.deref_mut();
        const auto pixels      = image.pixels.as_slice();
        auto       scratch     = trial.deref_mut();
        usize      next {};

        for (const auto& pass : passes(image.header.interlace)) {
            const auto columns = pass_extent(width, pass.x, pass.dx);
            if (! columns) continue;
            const auto length = usize(row_bytes_for(columns, layout.bits_per_pixel));
            slice<u8>  previous;
            usize      slot {};
            for (size_t y = pass.y; y < height; y += pass.dy) {
                auto current = pixels.subslice(usize(y) * stride, stride);
                if (pass.dx != 1) {
                    auto gathered = rows[slot].deref_mut().subslice(usize(), length);
                    transfer_columns(current, gathered, columns, layout.bits_per_pixel, pass, true);
                    current = gathered.as_ref();
                }
                auto payload  = encoded.subslice(next + usize(1), length);
                auto selected = filter;
                if (selected == Filter::Adaptive)
                    selected = filter_adaptive(
                        current, previous, payload, scratch.subslice(usize(), length), pixel_bytes);
                else
                    filter_row(selected, current, previous, payload, pixel_bytes);
                encoded[next] = u8(static_cast<unsigned>(selected));
                next += length + usize(1);
                previous = current;
                slot     = usize(1) - slot;
            }
        }
    }
    return Ok(rstd::move(output));
}

auto unpack_scanlines(const Header&          header,
                      const Layout&          layout,
                      slice<u8>              filtered,
                      const SharedAllocator& working = {}) -> PngResult<PngBuffer<u8>> {
    if (filtered.len() != layout.inflated_bytes) return Err(Error::InvalidData());
    PngBuffer<u8>           output(working.clone());
    array<PngBuffer<u8>, 2> rows { PngBuffer<u8>(working.clone()), PngBuffer<u8>(working.clone()) };
    if (! size_buffer(output, layout.pixel_bytes) ||
        (header.interlace == Interlace::Adam7 && (! size_buffer(rows[usize()], layout.row_bytes) ||
                                                  ! size_buffer(rows[usize(1)], layout.row_bytes))))
        return Err(Error::Allocation());

    {
        const auto width       = header.width.to_primitive();
        const auto height      = header.height.to_primitive();
        const auto stride      = layout.row_bytes;
        const auto pixel_bytes = usize((layout.bits_per_pixel + 7) / 8);
        auto       pixels      = output.deref_mut();
        usize      next {};

        for (const auto& pass : passes(header.interlace)) {
            const auto columns = pass_extent(width, pass.x, pass.dx);
            if (! columns) continue;
            const auto length = usize(row_bytes_for(columns, layout.bits_per_pixel));
            slice<u8>  previous;
            usize      slot {};
            for (size_t y = pass.y; y < height; y += pass.dy) {
                const auto filter = static_cast<Filter>(filtered[next].to_primitive());
                auto       dest   = pixels.subslice(usize(y) * stride, stride);
                auto       current =
                    pass.dx == 1 ? dest : rows[slot].deref_mut().subslice(usize(), length);
                auto unfiltered = unfilter_row(filter,
                                               filtered.subslice(next + usize(1), length),
                                               current,
                                               previous,
                                               pixel_bytes);
                if (unfiltered.is_err()) return Err(unfiltered.unwrap_err());
                if (pass.dx != 1)
                    transfer_columns(
                        current.as_ref(), dest, columns, layout.bits_per_pixel, pass, false);
                next += length + usize(1);
                previous = current.as_ref();
                slot     = usize(1) - slot;
            }
        }
    }
    return Ok(rstd::move(output));
}
} // namespace lipng
