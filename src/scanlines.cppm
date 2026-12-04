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

auto packed_sample(const rstd::byte* row, rstd::size_t x, unsigned bits) noexcept -> unsigned {
    const unsigned per_byte = 8 / bits;
    const auto     shift    = static_cast<unsigned>(per_byte - 1 - x % per_byte) * bits;
    return (static_cast<unsigned>(row[x / per_byte]) >> shift) & ((1u << bits) - 1);
}

void set_packed_sample(rstd::byte* row, rstd::size_t x, unsigned bits, unsigned sample) noexcept {
    const unsigned per_byte = 8 / bits;
    const auto     shift    = static_cast<unsigned>(per_byte - 1 - x % per_byte) * bits;
    const auto     mask     = ((1u << bits) - 1) << shift;
    auto&          value    = row[x / per_byte];
    value                   = static_cast<rstd::byte>((static_cast<unsigned>(value) & ~mask) |
                                                      ((sample << shift) & mask));
}

auto read_sample(const rstd::byte* row, rstd::size_t component, unsigned depth) noexcept
    -> unsigned {
    if (depth == 16) return (unsigned(row[component * 2]) << 8) | unsigned(row[component * 2 + 1]);
    return packed_sample(row, component, depth);
}

void write_sample(rstd::byte*  row,
                  rstd::size_t component,
                  unsigned     depth,
                  unsigned     value) noexcept {
    if (depth == 16) {
        row[component * 2]     = static_cast<rstd::byte>(value >> 8);
        row[component * 2 + 1] = static_cast<rstd::byte>(value & 255);
    } else {
        set_packed_sample(row, component, depth, value);
    }
}

namespace
{
using rstd::byte;
using rstd::size_t;
using rstd::uint64_t;

struct Pass {
    unsigned x, y, dx, dy;
};

constexpr Pass sequential[] = { { 0, 0, 1, 1 } };
constexpr Pass adam7[]      = { { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 },
                                { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 } };

auto passes(Interlace interlace) -> slice<Pass> {
    if (interlace == Interlace::None) return slice<Pass>::from_raw_parts(sequential, usize(1));
    return slice<Pass>::from_raw_parts(adam7, usize(7));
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

void transfer_columns(const byte* source,
                      byte*       dest,
                      size_t      count,
                      unsigned    bits,
                      const Pass& pass,
                      bool        gather) {
    size_t     source_x    = gather ? pass.x : 0;
    size_t     dest_x      = gather ? 0 : pass.x;
    const auto source_step = gather ? pass.dx : 1;
    const auto dest_step   = gather ? 1 : pass.dx;
    if (bits < 8) {
        if (gather) rstd::mem::memset(dest, u8(), usize(row_bytes_for(count, bits)));
        for (size_t i = 0; i < count; ++i, source_x += source_step, dest_x += dest_step) {
            set_packed_sample(dest, dest_x, bits, packed_sample(source, source_x, bits));
        }
        return;
    }
    const auto pixel_bytes = bits / 8;
    for (size_t i = 0; i < count; ++i, source_x += source_step, dest_x += dest_step) {
        for (unsigned channel_byte = 0; channel_byte < pixel_bytes; ++channel_byte) {
            dest[dest_x * pixel_bytes + channel_byte] =
                source[source_x * pixel_bytes + channel_byte];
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

auto predict(Filter      filter,
             const byte* current,
             const byte* previous,
             size_t      i,
             unsigned    pixel_bytes) -> unsigned {
    const auto left = i < pixel_bytes ? 0 : static_cast<unsigned>(current[i - pixel_bytes]);
    const auto up   = previous ? static_cast<unsigned>(previous[i]) : 0;
    switch (filter) {
    case Filter::Sub: return left;
    case Filter::Up: return up;
    case Filter::Average: return (left + up) / 2;
    case Filter::Paeth: {
        const auto top_left =
            previous && i >= pixel_bytes ? static_cast<unsigned>(previous[i - pixel_bytes]) : 0;
        return paeth(left, up, top_left);
    }
    default: return 0;
    }
}

} // namespace

void filter_row(Filter      filter,
                const byte* current,
                const byte* previous,
                byte*       dest,
                size_t      length,
                unsigned    pixel_bytes) {
    if (filter == Filter::None) {
        rstd::mem::memcpy(dest, current, usize(length));
        return;
    }
    for (size_t i = 0; i < length; ++i) {
        const auto residual =
            static_cast<unsigned>(current[i]) - predict(filter, current, previous, i, pixel_bytes);
        dest[i] = static_cast<byte>(residual & 255);
    }
}

namespace
{
auto score(const byte* residuals, size_t length) -> uint64_t {
    uint64_t total = 0;
    for (size_t i = 0; i < length; ++i) {
        const auto value = static_cast<unsigned>(residuals[i]);
        total += value <= 128 ? value : 256 - value;
    }
    return total;
}
} // namespace

auto filter_adaptive(const byte* current,
                     const byte* previous,
                     byte*       dest,
                     byte*       trial,
                     size_t      length,
                     unsigned    pixel_bytes) -> Filter {
    auto best = Filter::None;
    filter_row(best, current, previous, dest, length, pixel_bytes);
    auto             best_score = score(dest, length);
    constexpr Filter choices[]  = { Filter::Sub, Filter::Up, Filter::Average, Filter::Paeth };
    for (auto candidate : choices) {
        filter_row(candidate, current, previous, trial, length, pixel_bytes);
        const auto trial_score = score(trial, length);
        if (trial_score < best_score) {
            best       = candidate;
            best_score = trial_score;
            rstd::mem::memcpy(dest, trial, usize(length));
        }
    }
    return best;
}

auto size_buffer(Vec<u8>& buffer, usize size) -> bool {
    if (buffer.try_reserve_exact(size).is_err()) return false;
    buffer.resize(size, u8());
    return true;
}

auto unfilter_row(Filter            filter,
                  const rstd::byte* input,
                  rstd::byte*       output,
                  const rstd::byte* previous,
                  rstd::size_t      length,
                  unsigned          pixel_bytes) -> PngResult<empty> {
    if (static_cast<unsigned>(filter) > static_cast<unsigned>(Filter::Paeth))
        return Err(Error::InvalidData());
    if (filter == Filter::None) {
        if (input != output) rstd::mem::memcpy(output, input, usize(length));
    } else {
        for (rstd::size_t i = 0; i < length; ++i) {
            auto value = static_cast<unsigned>(input[i]);
            output[i]  = static_cast<rstd::byte>(
                (value + predict(filter, output, previous, i, pixel_bytes)) & 255);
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
    Vec<u8> output;
    Vec<u8> trial;
    Vec<u8> rows[2];
    if (! size_buffer(output, layout.inflated_bytes) ||
        (filter == Filter::Adaptive && ! size_buffer(trial, layout.row_bytes)) ||
        (image.header.interlace == Interlace::Adam7 &&
         (! size_buffer(rows[0], layout.row_bytes) || ! size_buffer(rows[1], layout.row_bytes))))
        return Err(Error::Allocation());

    const auto     width       = image.header.width.to_primitive();
    const auto     height      = image.header.height.to_primitive();
    const auto     stride      = layout.row_bytes.to_primitive();
    const unsigned pixel_bytes = (layout.bits_per_pixel + 7) / 8;
    auto*          next        = output.as_mut_slice().as_raw_ptr();
    const auto*    pixels      = image.pixels.as_slice().as_raw_ptr();
    auto*          try_row     = trial.as_mut_slice().as_raw_ptr();

    for (const auto& pass : passes(image.header.interlace)) {
        const auto columns = pass_extent(width, pass.x, pass.dx);
        if (! columns) continue;
        const auto  length     = static_cast<size_t>(row_bytes_for(columns, layout.bits_per_pixel));
        const byte* previous   = nullptr;
        size_t      row_number = 0;
        for (size_t y = pass.y; y < height; y += pass.dy, ++row_number) {
            const auto* current = pixels + y * stride;
            if (pass.dx != 1) {
                auto* gathered = rows[row_number % 2].as_mut_slice().as_raw_ptr();
                transfer_columns(current, gathered, columns, layout.bits_per_pixel, pass, true);
                current = gathered;
            }
            auto selected = filter;
            if (selected == Filter::Adaptive) {
                selected =
                    filter_adaptive(current, previous, next + 1, try_row, length, pixel_bytes);
            } else {
                filter_row(selected, current, previous, next + 1, length, pixel_bytes);
            }
            *next = static_cast<byte>(selected);
            next += length + 1;
            previous = current;
        }
    }
    return Ok(rstd::move(output));
}

auto unpack_scanlines(const Header& header, const Layout& layout, slice<u8> filtered)
    -> PngResult<Vec<u8>> {
    if (filtered.len() != layout.inflated_bytes) return Err(Error::InvalidData());
    Vec<u8> output;
    Vec<u8> rows[2];
    if (! size_buffer(output, layout.pixel_bytes) ||
        (header.interlace == Interlace::Adam7 &&
         (! size_buffer(rows[0], layout.row_bytes) || ! size_buffer(rows[1], layout.row_bytes))))
        return Err(Error::Allocation());

    const auto     width       = header.width.to_primitive();
    const auto     height      = header.height.to_primitive();
    const auto     stride      = layout.row_bytes.to_primitive();
    const unsigned pixel_bytes = (layout.bits_per_pixel + 7) / 8;
    const auto*    next        = filtered.as_raw_ptr();
    auto*          pixels      = output.as_mut_slice().as_raw_ptr();

    for (const auto& pass : passes(header.interlace)) {
        const auto columns = pass_extent(width, pass.x, pass.dx);
        if (! columns) continue;
        const auto  length     = static_cast<size_t>(row_bytes_for(columns, layout.bits_per_pixel));
        const byte* previous   = nullptr;
        size_t      row_number = 0;
        for (size_t y = pass.y; y < height; y += pass.dy, ++row_number) {
            const auto filter = static_cast<Filter>(*next++);
            auto*      dest   = pixels + y * stride;
            auto* current = pass.dx == 1 ? dest : rows[row_number % 2].as_mut_slice().as_raw_ptr();
            auto  unfiltered = unfilter_row(filter, next, current, previous, length, pixel_bytes);
            if (unfiltered.is_err()) return Err(unfiltered.unwrap_err());
            if (current != dest)
                transfer_columns(current, dest, columns, layout.bits_per_pixel, pass, false);
            next += length;
            previous = current;
        }
    }
    return Ok(rstd::move(output));
}
} // namespace lipng
