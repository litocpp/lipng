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

template<unsigned Depth>
void transfer_packed_columns(slice<u8>     source,
                             mut_ref<u8[]> dest,
                             size_t        count,
                             size_t        source_x,
                             size_t        dest_x,
                             unsigned      source_step,
                             unsigned      dest_step,
                             bool          gather) {
    constexpr unsigned samples_per_byte = 8 / Depth;
    constexpr unsigned sample_mask      = (1u << Depth) - 1;
    // The pass extent and row sizes bound both packed pixel indices.
    [[unsafe]] {
        const auto* input  = reinterpret_cast<const unsigned char*>(source.as_raw_ptr());
        auto*       output = reinterpret_cast<unsigned char*>(dest.as_raw_ptr());
        if (gather) __builtin_memset(output, 0, dest.len().to_primitive());
        for (size_t i = 0; i < count; ++i, source_x += source_step, dest_x += dest_step) {
            const auto source_shift = (samples_per_byte - 1 - source_x % samples_per_byte) * Depth;
            const auto dest_shift   = (samples_per_byte - 1 - dest_x % samples_per_byte) * Depth;
            const auto sample = (input[source_x / samples_per_byte] >> source_shift) & sample_mask;
            auto&      byte   = output[dest_x / samples_per_byte];
            byte              = static_cast<unsigned char>((byte & ~(sample_mask << dest_shift)) |
                                                           (sample << dest_shift));
        }
    }
}

void transfer_packed4_pairs(slice<u8>     source,
                            mut_ref<u8[]> dest,
                            size_t        count,
                            unsigned      first,
                            bool          gather) {
    const auto shift = (1u - first) * 4;
    const auto pairs = count / 2;
    // With a two-pixel step each sparse byte contributes one nibble in the same position.
    [[unsafe]] {
        const auto* input  = reinterpret_cast<const unsigned char*>(source.as_raw_ptr());
        auto*       output = reinterpret_cast<unsigned char*>(dest.as_raw_ptr());
        if (gather) {
            const auto sample = [shift](unsigned byte) {
                return (byte >> shift) & 15u;
            };
            for (size_t i = 0; i < pairs; ++i)
                output[i] = static_cast<unsigned char>((sample(input[2 * i]) << 4) |
                                                       sample(input[2 * i + 1]));
            if (count % 2 != 0)
                output[pairs] = static_cast<unsigned char>(sample(input[2 * pairs]) << 4);
        } else {
            const auto mask  = 15u << shift;
            const auto merge = [mask, shift](unsigned byte, unsigned sample) {
                return static_cast<unsigned char>((byte & ~mask) | ((sample & 15u) << shift));
            };
            for (size_t i = 0; i < pairs; ++i) {
                const auto byte   = input[i];
                output[2 * i]     = merge(output[2 * i], byte >> 4);
                output[2 * i + 1] = merge(output[2 * i + 1], byte);
            }
            if (count % 2 != 0) output[2 * pairs] = merge(output[2 * pairs], input[pairs] >> 4);
        }
    }
}

void transfer_columns(slice<u8>     source,
                      mut_ref<u8[]> dest,
                      size_t        count,
                      unsigned      bits,
                      const Pass&   pass,
                      bool          gather) {
    if (bits == 4 && pass.dx == 2) {
        transfer_packed4_pairs(source, dest, count, pass.x, gather);
        return;
    }
    const auto source_x    = gather ? pass.x : 0;
    const auto dest_x      = gather ? 0 : pass.x;
    const auto source_step = gather ? pass.dx : 1;
    const auto dest_step   = gather ? 1 : pass.dx;
    const auto copy_packed = [&]<unsigned depth>() {
        transfer_packed_columns<depth>(
            source, dest, count, source_x, dest_x, source_step, dest_step, gather);
    };
    const auto copy_pixels = [&]<size_t pixel_bytes>() {
        [[unsafe]] {
            const auto* input         = source.as_raw_ptr() + source_x * pixel_bytes;
            auto*       output        = dest.as_raw_ptr() + dest_x * pixel_bytes;
            const auto  input_stride  = source_step * pixel_bytes;
            const auto  output_stride = dest_step * pixel_bytes;
            for (size_t i = 0; i < count; ++i)
                __builtin_memcpy(output + i * output_stride, input + i * input_stride, pixel_bytes);
        }
    };
    switch (bits) {
    case 1: copy_packed.template operator()<1>(); break;
    case 2: copy_packed.template operator()<2>(); break;
    case 4: copy_packed.template operator()<4>(); break;
    case 8: copy_pixels.template operator()<1>(); break;
    case 16: copy_pixels.template operator()<2>(); break;
    case 24: copy_pixels.template operator()<3>(); break;
    case 32: copy_pixels.template operator()<4>(); break;
    case 48: copy_pixels.template operator()<6>(); break;
    case 64: copy_pixels.template operator()<8>(); break;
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

template<size_t channels>
void reconstruct_paeth(slice<u8> input, slice<u8> previous, mut_ref<u8[]> output) {
    using Bytes     = rstd::simd::Simd<u8, 4>;
    using Samples   = rstd::simd::Simd<i16, 4>;
    const auto load = [](const auto* source) {
        array<u8, 4> bytes {};
        [[unsafe]] { __builtin_memcpy(bytes.as_mut_slice().as_raw_ptr(), source, channels); }
        return Bytes::from_array(bytes);
    };
    Samples left, top_left;
    [[unsafe]] {
        const auto* source = input.as_raw_ptr();
        const auto* above  = previous.as_raw_ptr();
        auto*       dest   = output.as_raw_ptr();
        const auto  width  = input.len().to_primitive();
        for (size_t offset = 0; offset < width; offset += channels) {
            const auto up        = load(above + offset).template cast<i16>();
            const auto from_left = up - top_left;
            const auto from_up   = left - top_left;
            const auto a         = from_left.wrapping_abs();
            const auto b         = from_up.wrapping_abs();
            const auto c         = (from_left + from_up).wrapping_abs();
            const auto nearest =
                (a.simd_le(b) & a.simd_le(c)).select(left, b.simd_le(c).select(up, top_left));
            const auto reconstructed = load(source + offset) + nearest.template cast<u8>();
            left                     = reconstructed.template cast<i16>();
            top_left                 = up;
            auto bytes               = reconstructed.to_array();
            __builtin_memcpy(dest + offset, bytes.as_slice().as_raw_ptr(), channels);
        }
    }
}

template<Filter filter, bool has_above, bool reconstruct, bool score>
auto transform_row(slice<u8>     input,
                   slice<u8>     previous,
                   mut_ref<u8[]> output,
                   usize         pixel_bytes,
                   uint64_t      limit) -> uint64_t {
    const auto width  = input.len().to_primitive();
    const auto stride = pixel_bytes.to_primitive();
    uint64_t   total  = 0;
    [[unsafe]] {
        const auto* source      = reinterpret_cast<const unsigned char*>(input.as_raw_ptr());
        const auto* above       = reinterpret_cast<const unsigned char*>(previous.as_raw_ptr());
        auto*       destination = reinterpret_cast<unsigned char*>(output.as_raw_ptr());
        const auto* current     = reconstruct ? destination : source;
        const auto  store       = [&](size_t i, unsigned predicted) {
            [[unsafe]] {
                const auto value = static_cast<unsigned char>(reconstruct ? source[i] + predicted
                                                                          : source[i] - predicted);
                destination[i]   = value;
                if constexpr (score) total += value <= 128 ? value : 256u - value;
            }
        };
        size_t i = 0;
        if constexpr (filter == Filter::Average || filter == Filter::Paeth ||
                      filter == Filter::Sub) {
            for (; i < stride && i < width; ++i) {
                unsigned predicted = 0;
                if constexpr (has_above && filter == Filter::Average) predicted = above[i] / 2;
                if constexpr (has_above && filter == Filter::Paeth) predicted = above[i];
                store(i, predicted);
            }
        }
        for (; i < width; ++i) {
            unsigned predicted = 0;
            if constexpr (filter == Filter::Sub) predicted = current[i - stride];
            if constexpr (filter == Filter::Up && has_above) predicted = above[i];
            if constexpr (filter == Filter::Average)
                predicted = (current[i - stride] + (has_above ? above[i] : 0u)) / 2;
            if constexpr (filter == Filter::Paeth)
                predicted = paeth(current[i - stride], above[i], above[i - stride]);
            store(i, predicted);
            if constexpr (score) {
                if (total >= limit) break;
            }
        }
    }
    return total;
}

template<bool reconstruct, bool score = false>
auto apply_filter(Filter        filter,
                  slice<u8>     input,
                  slice<u8>     previous,
                  mut_ref<u8[]> output,
                  usize         pixel_bytes,
                  uint64_t      limit = 0) -> uint64_t {
    if (previous.is_empty()) {
        if (filter == Filter::Up) filter = Filter::None;
        if (filter == Filter::Paeth) filter = Filter::Sub;
    }
    switch (filter) {
    case Filter::Sub:
        return transform_row<Filter::Sub, false, reconstruct, score>(
            input, previous, output, pixel_bytes, limit);
    case Filter::Up:
        return transform_row<Filter::Up, true, reconstruct, score>(
            input, previous, output, pixel_bytes, limit);
    case Filter::Average:
        if (previous.is_empty())
            return transform_row<Filter::Average, false, reconstruct, score>(
                input, previous, output, pixel_bytes, limit);
        return transform_row<Filter::Average, true, reconstruct, score>(
            input, previous, output, pixel_bytes, limit);
    case Filter::Paeth:
        if constexpr (reconstruct) {
            if (pixel_bytes == usize(3)) {
                reconstruct_paeth<3>(input, previous, output);
                return 0;
            }
            if (pixel_bytes == usize(4)) {
                reconstruct_paeth<4>(input, previous, output);
                return 0;
            }
        }
        return transform_row<Filter::Paeth, true, reconstruct, score>(
            input, previous, output, pixel_bytes, limit);
    default:
        if constexpr (score)
            return transform_row<Filter::None, false, reconstruct, true>(
                input, previous, output, pixel_bytes, limit);
        if (input.as_raw_ptr() != output.as_raw_ptr()) rstd::slice_::copy_from_slice(output, input);
        return 0;
    }
}

} // namespace

void filter_row(Filter        filter,
                slice<u8>     current,
                slice<u8>     previous,
                mut_ref<u8[]> dest,
                usize         pixel_bytes) {
    apply_filter<false>(filter, current, previous, dest, pixel_bytes);
}

auto filter_adaptive(slice<u8>     current,
                     slice<u8>     previous,
                     mut_ref<u8[]> dest,
                     mut_ref<u8[]> trial,
                     usize         pixel_bytes) -> Filter {
    auto best = Filter::None;
    auto best_score =
        apply_filter<false, true>(best, current, previous, dest, pixel_bytes, ~uint64_t(0));
    auto             best_row      = dest;
    auto             candidate_row = trial;
    constexpr Filter choices[]     = { Filter::Sub, Filter::Up, Filter::Average, Filter::Paeth };
    for (auto candidate : choices) {
        if (best_score == 0) break;
        const auto trial_score = apply_filter<false, true>(
            candidate, current, previous, candidate_row, pixel_bytes, best_score);
        if (trial_score < best_score) {
            best       = candidate;
            best_score = trial_score;
            rstd::swap(best_row, candidate_row);
        }
    }
    if (best_row.as_raw_ptr() != dest.as_raw_ptr())
        rstd::slice_::copy_from_slice(dest, best_row.as_ref());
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
    apply_filter<true>(filter, input, previous, output, pixel_bytes);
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

auto pack_scanlines(const Image& image, const Layout& layout, Filter filter, auto&& write)
    -> PngResult<empty> {
    Vec<u8>           output;
    Vec<u8>           trial;
    array<Vec<u8>, 2> rows;
    if (! size_buffer(output, layout.row_bytes + usize(1)) ||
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
        usize      remaining   = layout.inflated_bytes;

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
                auto payload  = encoded.subslice(usize(1), length);
                auto selected = filter;
                if (selected == Filter::Adaptive)
                    selected = filter_adaptive(
                        current, previous, payload, scratch.subslice(usize(), length), pixel_bytes);
                else
                    filter_row(selected, current, previous, payload, pixel_bytes);
                encoded[usize()]     = u8(static_cast<unsigned>(selected));
                const auto row_bytes = length + usize(1);
                remaining -= row_bytes;
                auto sent =
                    write(encoded.as_ref().subslice(usize(), row_bytes), remaining == usize());
                if (sent.is_err()) return sent;
                previous = current;
                slot     = usize(1) - slot;
            }
        }
    }
    return Ok(empty {});
}

auto decode_scanlines(const Header&          header,
                      const Layout&          layout,
                      const SharedAllocator& working,
                      auto                   allocate,
                      auto                   remaining_budget,
                      auto                   read,
                      auto                   finish) -> PngResult<PngBuffer<u8>> {
    PngBuffer<u8> output(working.clone());
    auto          allocated = allocate(output, layout.pixel_bytes);
    if (allocated.is_err()) return Err(allocated.unwrap_err());

    const auto    before_scratch = remaining_budget();
    Option<Error> row_error;
    {
        array<PngBuffer<u8>, 2> rows { PngBuffer<u8>(working.clone()),
                                       PngBuffer<u8>(working.clone()) };
        if (header.interlace == Interlace::Adam7) {
            for (auto& row : rows) {
                allocated = allocate(row, layout.row_bytes);
                if (allocated.is_err()) return Err(allocated.unwrap_err());
            }
        }
        const auto one_row = layout.row_bytes + usize(1);
        const auto target = rstd::min(layout.inflated_bytes, rstd::cmp::max(one_row, usize(65536)));
        const auto buffer_size = rstd::cmp::max(one_row, rstd::min(target, remaining_budget()));
        PngBuffer<u8> filtered(working.clone());
        allocated = allocate(filtered, buffer_size);
        if (allocated.is_err()) return Err(allocated.unwrap_err());

        const auto width       = header.width.to_primitive();
        const auto height      = header.height.to_primitive();
        const auto stride      = layout.row_bytes;
        const auto pixel_bytes = usize((layout.bits_per_pixel + 7) / 8);
        auto       pixels      = output.deref_mut();

        for (const auto& pass : passes(header.interlace)) {
            const auto columns = pass_extent(width, pass.x, pass.dx);
            if (! columns) continue;
            const auto length     = usize(row_bytes_for(columns, layout.bits_per_pixel));
            const auto packet     = length + usize(1);
            const auto batch_rows = (buffer_size / packet).to_primitive();
            slice<u8>  previous;
            usize      slot {};
            const auto pass_rows = pass_extent(height, pass.y, pass.dy);
            size_t     y         = pass.y;
            for (size_t done = 0; done < pass_rows;) {
                const auto count  = rstd::min(batch_rows, pass_rows - done);
                auto       block  = filtered.deref_mut().subslice(usize(), packet * usize(count));
                auto       loaded = read(block);
                if (loaded.is_err()) return Err(loaded.unwrap_err());
                done += count;
                if (row_error.is_some()) continue;
                for (usize offset {}; offset < block.len(); offset += packet, y += pass.dy) {
                    const auto filter = static_cast<Filter>(block[offset].get().to_primitive());
                    auto       dest   = pixels.subslice(usize(y) * stride, stride);
                    auto       current =
                        pass.dx == 1 ? dest : rows[slot].deref_mut().subslice(usize(), length);
                    auto unfiltered =
                        unfilter_row(filter,
                                     block.as_ref().subslice(offset + usize(1), length),
                                     current,
                                     previous,
                                     pixel_bytes);
                    if (unfiltered.is_err()) {
                        row_error = Some(unfiltered.unwrap_err());
                        break;
                    }
                    if (pass.dx != 1)
                        transfer_columns(
                            current.as_ref(), dest, columns, layout.bits_per_pixel, pass, false);
                    previous = current.as_ref();
                    slot     = usize(1) - slot;
                }
            }
        }
    }
    auto completed = finish(before_scratch - remaining_budget());
    if (completed.is_err()) return Err(completed.unwrap_err());
    if (row_error.is_some()) return Err(row_error.unwrap());
    return Ok(rstd::move(output));
}
} // namespace lipng
