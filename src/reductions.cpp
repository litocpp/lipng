module lipng;
import :reductions;
import :chunks;
import :scanlines;
import :types;

using namespace rstd::prelude;

namespace lipng
{
namespace
{
using rstd::byte;
using rstd::size_t;

struct Rows {
    slice<u8> pixels;
    size_t    width;
    size_t    height;
    size_t    stride;

    auto row(size_t y) const noexcept -> const byte* { return pixels.as_raw_ptr() + y * stride; }
};

auto rows_of(const Image& image) -> Rows {
    auto height = image.header.height.to_primitive();
    return { image.pixels.as_slice(),
             image.header.width.to_primitive(),
             height,
             image.pixels.len().to_primitive() / height };
}

auto make_image(Header header, usize maximum) -> PngResult<Image> {
    auto layout = make_layout(header, maximum);
    if (layout.is_err()) return Err(layout.unwrap_err());
    auto  length = layout.unwrap().pixel_bytes;
    Image output;
    output.header = header;
    if (output.pixels.try_reserve_exact(length).is_err()) return Err(Error::Allocation());
    output.pixels.resize(length, u8());
    return Ok(rstd::move(output));
}

struct Pixel {
    unsigned red, green, blue, alpha;

    auto same_color(Pixel other) const noexcept -> bool {
        return red == other.red && green == other.green && blue == other.blue;
    }
    auto neutral() const noexcept -> bool { return red == green && red == blue; }
};

auto pixel_from_key(TransparentColor color, unsigned scale) noexcept -> Pixel {
    return { color.red.to_primitive() * scale,
             color.green.to_primitive() * scale,
             color.blue.to_primitive() * scale,
             0 };
}

auto sample(const byte* row, size_t component, unsigned depth) noexcept -> unsigned {
    if (depth == 16) return (unsigned(row[component * 2]) << 8) | unsigned(row[component * 2 + 1]);
    return packed_sample(row, component, depth);
}

void set_sample(byte* row, size_t component, unsigned depth, unsigned value) noexcept {
    if (depth == 16) {
        row[component * 2]     = static_cast<byte>(value >> 8);
        row[component * 2 + 1] = static_cast<byte>(value & 255);
    } else {
        set_packed_sample(row, component, depth, value);
    }
}

struct DirectPixels {
    Rows          rows;
    unsigned      depth;
    unsigned      scale;
    bool          gray;
    bool          alpha;
    Option<Pixel> key;

    explicit DirectPixels(const Image& image)
        : rows(rows_of(image)),
          depth(image.header.bit_depth.to_primitive()),
          scale(sample_scale(depth)),
          gray(is_grayscale(image.header.color_type)),
          alpha(has_alpha(image.header.color_type)) {
        if (image.transparent_color.is_some()) {
            auto color = *image.transparent_color;
            if (gray) color.green = color.blue = color.red;
            key = Some(pixel_from_key(color, scale));
        }
    }

    auto read(const byte* row, size_t x) const noexcept -> Pixel {
        auto  colors = gray ? 1u : 3u;
        auto  start  = x * (colors + unsigned(alpha));
        auto  red    = sample(row, start, depth) * scale;
        Pixel pixel { red, red, red, 65535 };
        if (! gray) {
            pixel.green = sample(row, start + 1, depth) * scale;
            pixel.blue  = sample(row, start + 2, depth) * scale;
        }
        if (alpha)
            pixel.alpha = sample(row, start + colors, depth) * scale;
        else if (key.is_some() && pixel.same_color(*key))
            pixel.alpha = 0;
        return pixel;
    }

    auto visit(const auto& function) const -> bool {
        for (size_t y = 0; y < rows.height; ++y) {
            auto row = rows.row(y);
            for (size_t x = 0; x < rows.width; ++x)
                if (! function(read(row, x), x, y)) return false;
        }
        return true;
    }
};

struct DirectAnalysis {
    bool          neutral         = true;
    bool          exact_eight     = true;
    bool          removable_alpha = true;
    bool          transparent     = false;
    unsigned      gray_depth      = 1;
    Option<Pixel> alpha_key;
};

auto gray_depth(unsigned sample) noexcept -> unsigned {
    for (auto depth : { 1u, 2u, 4u, 8u })
        if (sample % sample_scale(depth) == 0) return depth;
    return 16;
}

auto analyze(const DirectPixels& pixels) -> DirectAnalysis {
    DirectAnalysis analysis;
    pixels.visit([&](Pixel pixel, size_t, size_t) {
        analysis.neutral &= pixel.neutral();
        constexpr auto scale = sample_scale(8);
        analysis.exact_eight &= pixel.red % scale == 0 && pixel.green % scale == 0 &&
                                pixel.blue % scale == 0 && pixel.alpha % scale == 0;
        if (analysis.neutral && analysis.gray_depth != 16) {
            auto depth = gray_depth(pixel.red);
            if (depth > analysis.gray_depth) analysis.gray_depth = depth;
        }
        if (pixel.alpha == 0) {
            analysis.transparent = true;
            if (pixels.alpha) {
                if (analysis.alpha_key.is_none())
                    analysis.alpha_key = Some(Pixel(pixel));
                else
                    analysis.removable_alpha &= pixel.same_color(*analysis.alpha_key);
            }
        } else {
            analysis.removable_alpha &= pixel.alpha == 65535;
        }
        return true;
    });
    if (pixels.alpha && analysis.removable_alpha && analysis.alpha_key.is_some()) {
        auto key                 = *analysis.alpha_key;
        analysis.removable_alpha = pixels.visit([&](Pixel pixel, size_t, size_t) {
            return pixel.alpha == 0 || ! pixel.same_color(key);
        });
    }
    return analysis;
}

auto copy_suggested_palette(const Image& source, Image& output) -> PngResult<empty> {
    if (output.palette.try_reserve_exact(source.palette.len()).is_err())
        return Err(Error::Allocation());
    for (const auto& entry : source.palette) output.palette.push(Rgb8(entry));
    return Ok(empty {});
}

auto make_direct(const Image&          source,
                 const DirectPixels&   pixels,
                 const DirectAnalysis& analysis,
                 Header                header,
                 usize                 maximum) -> PngResult<Option<Image>> {
    auto                     depth = header.bit_depth.to_primitive();
    auto                     scale = sample_scale(depth);
    auto                     gray  = is_grayscale(header.color_type);
    auto                     alpha = has_alpha(header.color_type);
    Option<TransparentColor> transparency;
    if (! alpha) {
        const auto& key = pixels.alpha ? analysis.alpha_key : pixels.key;
        if (key.is_some() && (! gray || key->neutral())) {
            if (key->red % scale || key->green % scale || key->blue % scale) {
                if (analysis.transparent) return Ok(Option<Image>());
            } else {
                transparency = Some(TransparentColor {
                    u16(key->red / scale), u16(key->green / scale), u16(key->blue / scale) });
            }
        }
    }
    auto made = make_image(header, maximum);
    if (made.is_err()) return Err(made.unwrap_err());
    auto output              = made.unwrap();
    output.transparent_color = rstd::move(transparency);
    auto copied              = copy_suggested_palette(source, output);
    if (copied.is_err()) return Err(copied.unwrap_err());
    auto data   = output.pixels.as_mut_slice().as_raw_ptr();
    auto stride = output.pixels.len().to_primitive() / pixels.rows.height;
    auto colors = gray ? 1u : 3u;
    pixels.visit([&](Pixel pixel, size_t x, size_t y) {
        auto row = data + y * stride;
        auto i   = x * (colors + unsigned(alpha));
        set_sample(row, i, depth, pixel.red / scale);
        if (! gray) {
            set_sample(row, i + 1, depth, pixel.green / scale);
            set_sample(row, i + 2, depth, pixel.blue / scale);
        }
        if (alpha) set_sample(row, i + colors, depth, pixel.alpha / scale);
        return true;
    });
    return Ok(Some(rstd::move(output)));
}

constexpr unsigned palette_capacity = 256;

struct Palette {
    uint32_t colors[palette_capacity] {};
    unsigned count = 0;
};

struct PaletteLookup {
    Palette  palette;
    unsigned slots[2 * palette_capacity] {};

    auto insert(uint32_t color) -> unsigned {
        constexpr auto mask = 2 * palette_capacity - 1;
        auto           hash = color ^ (color >> 16);
        hash *= 0x7feb352d;
        auto slot = (hash ^ (hash >> 15)) & mask;
        while (slots[slot] != 0) {
            auto index = slots[slot] - 1;
            if (palette.colors[index] == color) return index;
            slot = (slot + 1) & mask;
        }
        if (palette.count == palette_capacity) return palette_capacity;
        auto index            = palette.count++;
        palette.colors[index] = color;
        slots[slot]           = index + 1;
        return index;
    }
};

auto rgba(unsigned r, unsigned g, unsigned b, unsigned a) noexcept -> uint32_t {
    return (r << 24) | (g << 16) | (b << 8) | a;
}

auto rgba(Pixel pixel) noexcept -> uint32_t {
    return rgba(pixel.red >> 8, pixel.green >> 8, pixel.blue >> 8, pixel.alpha >> 8);
}

auto palette_of(const Image& image) noexcept -> Palette {
    Palette palette;
    palette.count = static_cast<unsigned>(image.palette.len().to_primitive());
    for (unsigned i = 0; i < palette.count; ++i) {
        const auto& color = image.palette[usize(i)];
        auto alpha = usize(i) < image.palette_alpha.len() ? image.palette_alpha[usize(i)] : u8(255);
        palette.colors[i] = rgba(color.red.to_primitive(),
                                 color.green.to_primitive(),
                                 color.blue.to_primitive(),
                                 alpha.to_primitive());
    }
    return palette;
}

auto palette_depth(unsigned colors) noexcept -> unsigned {
    if (colors <= 2) return 1;
    if (colors <= 4) return 2;
    if (colors <= 16) return 4;
    return 8;
}

auto palette_sort_key(uint32_t color) noexcept -> int {
    auto alpha = int(color & 255u);
    auto luma =
        299 * int(color >> 24) + 587 * int((color >> 16) & 255u) + 114 * int((color >> 8) & 255u);
    return ((alpha & 254) << 18) + (alpha & 1) - luma;
}

struct PaletteMapping {
    Palette  palette;
    unsigned indices[palette_capacity] {};
};

auto identity_mapping(const Palette& palette) -> PaletteMapping {
    PaletteMapping mapping { palette };
    for (unsigned i = 0; i < palette.count; ++i) mapping.indices[i] = i;
    return mapping;
}

struct PaletteOrder {
    unsigned                    colors[palette_capacity] {};
    array<u8, palette_capacity> indices {};
    unsigned                    alpha_count = 0;
    bool                        changed     = false;
};

auto palette_order(const PaletteMapping& mapping, unsigned input_count, bool sort) -> PaletteOrder {
    const auto&  palette = mapping.palette;
    PaletteOrder result;
    for (unsigned i = 0; i < palette.count; ++i) {
        auto j = i;
        if (sort) {
            auto key = palette_sort_key(palette.colors[i]);
            while (j != 0 && palette_sort_key(palette.colors[result.colors[j - 1]]) > key) {
                result.colors[j] = result.colors[j - 1];
                --j;
            }
        }
        result.colors[j] = i;
        result.changed |= i != j;
    }
    unsigned inverted[palette_capacity];
    for (unsigned i = 0; i < palette.count; ++i) {
        inverted[result.colors[i]] = i;
        if ((palette.colors[result.colors[i]] & 255u) != 255u) result.alpha_count = i + 1;
    }
    for (unsigned i = 0; i < input_count; ++i)
        result.indices[usize(i)] = u8(inverted[mapping.indices[i]]);
    return result;
}

auto make_indexed(Header              header,
                  Rows                rows,
                  unsigned            old_depth,
                  const Palette&      palette,
                  const PaletteOrder& order,
                  usize               maximum) -> PngResult<Image> {
    auto depth        = palette_depth(palette.count);
    header.color_type = ColorType::Indexed;
    header.bit_depth  = u8(depth);
    auto made         = make_image(header, maximum);
    if (made.is_err()) return Err(made.unwrap_err());
    auto output = made.unwrap();
    if (output.palette.try_reserve_exact(usize(palette.count)).is_err() ||
        output.palette_alpha.try_reserve_exact(usize(order.alpha_count)).is_err())
        return Err(Error::Allocation());
    for (unsigned i = 0; i < palette.count; ++i) {
        auto color = palette.colors[order.colors[i]];
        output.palette.push({ u8(color >> 24), u8((color >> 16) & 255u), u8((color >> 8) & 255u) });
        if (i < order.alpha_count) output.palette_alpha.push(u8(color & 255u));
    }
    auto data   = output.pixels.as_mut_slice().as_raw_ptr();
    auto stride = output.pixels.len().to_primitive() / rows.height;
    for (size_t y = 0; y < rows.height; ++y) {
        auto input  = rows.row(y);
        auto target = data + y * stride;
        for (size_t x = 0; x < rows.width; ++x) {
            auto old = usize(packed_sample(input, x, old_depth));
            set_packed_sample(target, x, depth, order.indices[old].to_primitive());
        }
    }
    return Ok(rstd::move(output));
}

auto try_palette(const Image&             source,
                 Rows                     rows,
                 unsigned                 old_depth,
                 unsigned                 input_count,
                 const PaletteMapping&    mapping,
                 const ReductionMetadata& metadata,
                 usize                    maximum,
                 const auto&              evaluate) -> PngResult<empty> {
    const auto& palette = mapping.palette;
    auto        indexed = source.header.color_type == ColorType::Indexed;
    for (bool sort : { false, true }) {
        auto order = palette_order(mapping, input_count, sort);
        if ((sort && ! order.changed) ||
            (indexed && ! order.changed && palette.count == input_count &&
             palette_depth(palette.count) == old_depth &&
             source.palette_alpha.len() == usize(order.alpha_count)))
            continue;
        auto made = make_indexed(source.header, rows, old_depth, palette, order, maximum);
        if (made.is_err()) return Err(made.unwrap_err());
        auto      candidate = made.unwrap();
        slice<u8> palette_map;
        if (indexed)
            palette_map = slice<u8>::from_raw_parts(order.indices.as_slice().as_raw_ptr(),
                                                    usize(input_count));
        auto copied = copy_reduction_chunks(source, candidate, metadata, palette_map);
        if (copied.is_err()) return Err(copied.unwrap_err());
        if (! copied.unwrap()) continue;
        auto result = evaluate(candidate);
        if (result.is_err()) return Err(result.unwrap_err());
    }
    return Ok(empty {});
}

auto compact_palette(Rows                     rows,
                     unsigned                 depth,
                     const Palette&           palette,
                     const ReductionMetadata& metadata) -> PaletteMapping {
    bool used[palette_capacity] {};
    for (size_t y = 0; y < rows.height; ++y) {
        auto row = rows.row(y);
        for (size_t x = 0; x < rows.width; ++x) used[packed_sample(row, x, depth)] = true;
    }
    if (metadata.background_index.is_some()) used[metadata.background_index->to_primitive()] = true;
    PaletteLookup  lookup;
    PaletteMapping result;
    for (unsigned i = 0; i < palette.count; ++i) {
        if (used[i]) result.indices[i] = lookup.insert(palette.colors[i]);
    }
    result.palette = lookup.palette;
    return result;
}

auto reduce_palette(const Image&             image,
                    const ReductionMetadata& metadata,
                    usize                    maximum,
                    const auto&              evaluate) -> PngResult<empty> {
    auto palette  = palette_of(image);
    auto rows     = rows_of(image);
    auto depth    = image.header.bit_depth.to_primitive();
    auto original = identity_mapping(palette);
    auto trial =
        try_palette(image, rows, depth, palette.count, original, metadata, maximum, evaluate);
    if (trial.is_err() || metadata.histogram) return trial;
    auto compact = compact_palette(rows, depth, palette, metadata);
    if (compact.palette.count == palette.count) return Ok(empty {});
    return try_palette(image, rows, depth, palette.count, compact, metadata, maximum, evaluate);
}

auto truecolor_to_palette(const Image&             source,
                          const DirectPixels&      pixels,
                          const ReductionMetadata& metadata,
                          usize                    maximum,
                          const auto&              evaluate) -> PngResult<empty> {
    if (pixels.gray || ! source.palette.is_empty()) return Ok(empty {});
    Vec<u8> indices;
    if (indices.try_reserve_exact(usize(pixels.rows.width * pixels.rows.height)).is_err())
        return Err(Error::Allocation());
    PaletteLookup lookup;
    auto          complete = pixels.visit([&](Pixel pixel, size_t, size_t) {
        auto index = lookup.insert(rgba(pixel));
        if (index == palette_capacity) return false;
        indices.push(u8(index));
        return true;
    });
    if (! complete) return Ok(empty {});
    if (metadata.background.is_some()) {
        auto background = pixel_from_key(*metadata.background, 1);
        if (background.red % 257 || background.green % 257 || background.blue % 257)
            return Ok(empty {});
        auto color = rgba(background) >> 8;
        bool found = false;
        for (unsigned i = 0; i < lookup.palette.count; ++i)
            found |= (lookup.palette.colors[i] >> 8) == color;
        if (! found && lookup.insert((color << 8) | 255u) == palette_capacity) return Ok(empty {});
    }
    auto rows    = pixels.rows;
    rows.pixels  = indices.as_slice();
    rows.stride  = rows.width;
    auto mapping = identity_mapping(lookup.palette);
    return try_palette(source, rows, 8, lookup.palette.count, mapping, metadata, maximum, evaluate);
}
} // namespace

auto try_reductions(const Image& image, usize maximum, EvaluateReduction evaluate)
    -> PngResult<empty> {
    auto metadata = reduction_metadata(image);
    if (! metadata.valid_background) return Ok(empty {});
    if (image.header.color_type == ColorType::Indexed)
        return reduce_palette(image, metadata, maximum, evaluate);

    DirectPixels        pixels(image);
    auto                analysis = analyze(pixels);
    constexpr ColorType targets[] {
        ColorType::Grayscale, ColorType::GrayscaleAlpha, ColorType::Rgb, ColorType::Rgba
    };
    for (auto color : targets) {
        auto gray  = is_grayscale(color);
        auto alpha = has_alpha(color);
        if ((gray && (! analysis.neutral || ! image.palette.is_empty())) ||
            (! gray && pixels.gray) || (alpha && ! pixels.alpha) ||
            (! alpha && pixels.alpha && ! analysis.removable_alpha))
            continue;
        auto minimum = gray && ! alpha ? analysis.gray_depth : analysis.exact_eight ? 8u : 16u;
        for (auto depth : { 1u, 2u, 4u, 8u, 16u }) {
            if (depth < minimum || depth > pixels.depth ||
                (color == image.header.color_type && depth == pixels.depth))
                continue;
            auto header       = image.header;
            header.color_type = color;
            header.bit_depth  = u8(depth);
            auto made         = make_direct(image, pixels, analysis, header, maximum);
            if (made.is_err()) return Err(made.unwrap_err());
            auto candidate = made.unwrap();
            if (candidate.is_none()) continue;
            auto& output = *candidate;
            auto  copied = copy_reduction_chunks(image, output, metadata);
            if (copied.is_err()) return Err(copied.unwrap_err());
            if (! copied.unwrap()) continue;
            auto result = evaluate(output);
            if (result.is_err()) return Err(result.unwrap_err());
        }
    }
    if (analysis.exact_eight)
        return truecolor_to_palette(image, pixels, metadata, maximum, evaluate);
    return Ok(empty {});
}
} // namespace lipng
