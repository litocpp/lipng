module lipng;
import :chunks;
import :decoder;
import :scanlines;
import licrypto;

using namespace rstd::prelude;
using rstd::uint32_t;

namespace lipng
{
namespace
{
constexpr array<u8, 8> signature { u8(137), u8('P'), u8('N'), u8('G'),
                                   u8(13),  u8(10),  u8(26),  u8(10) };
constexpr uint32_t     max_chunk_length = 0x7fffffff;

auto subspan(slice<u8> bytes, usize start, usize length) noexcept -> slice<u8> {
    return slice<u8>::from_raw_parts(bytes.as_raw_ptr() + start.to_primitive(), length);
}

auto put_u32(Vec<u8>& bytes, uint32_t value) -> void {
    auto encoded = u32(value).to_be_bytes();
    bytes.extend_from_slice(encoded.as_slice());
}

auto chunk_name(uint32_t kind) noexcept -> array<u8, 4> {
    return { u8(kind >> 24), u8((kind >> 16) & 255u), u8((kind >> 8) & 255u), u8(kind & 255u) };
}

auto valid_name(uint32_t kind) noexcept -> bool {
    auto name = chunk_name(kind);
    for (const auto byte : name.as_slice()) {
        auto lower = byte.to_primitive() | 32u;
        if (lower < 'a' || lower > 'z') return false;
    }
    return true;
}

constexpr auto is_ancillary(uint32_t kind) noexcept -> bool {
    return (kind & 0x20000000) != 0;
}
constexpr auto is_safe_to_copy(uint32_t kind) noexcept -> bool {
    return (kind & 0x20) != 0;
}
constexpr auto uses_reserved_bit(uint32_t kind) noexcept -> bool {
    return (kind & 0x2000) != 0;
}
constexpr auto is_animation(uint32_t kind) noexcept -> bool {
    return kind == tag("acTL") || kind == tag("fcTL") || kind == tag("fdAT");
}

struct ChunkView {
    uint32_t  kind;
    slice<u8> data;
};

auto next_chunk(slice<u8> bytes, usize& position) -> PngResult<ChunkView> {
    auto start     = position;
    auto remaining = bytes.len() - start;
    if (remaining < usize(12)) return Err(Error::UnexpectedEof().at(start));
    auto count = read_u32(bytes, start);
    auto kind  = read_u32(bytes, start + usize(4));
    if (count > max_chunk_length || ! valid_name(kind)) return Err(Error::InvalidData().at(start));
    auto length = usize(count);
    if (length > remaining - usize(12)) return Err(Error::UnexpectedEof().at(start));
    auto expected   = read_u32(bytes, start + usize(8) + length);
    auto calculated = licrypto::crc32_ieee(subspan(bytes, start + usize(4), usize(4) + length));
    if (calculated != u32(expected)) return Err(Error::ChecksumMismatch().at(start));
    position += length + usize(12);
    return Ok(ChunkView { kind, subspan(bytes, start + usize(8), length) });
}

enum class Before
{
    Anywhere,
    Data,
    Palette
};

struct AncillaryRule {
    uint32_t kind;
    Before   before;
    bool     repeatable = false;
};

constexpr AncillaryRule ancillary_rules[] {
    { tag("bKGD"), Before::Data },           { tag("hIST"), Before::Data },
    { tag("cHRM"), Before::Palette },        { tag("cICP"), Before::Palette },
    { tag("gAMA"), Before::Palette },        { tag("iCCP"), Before::Palette },
    { tag("mDCV"), Before::Palette },        { tag("cLLI"), Before::Palette },
    { tag("sBIT"), Before::Palette },        { tag("sRGB"), Before::Palette },
    { tag("eXIf"), Before::Data },           { tag("pHYs"), Before::Data },
    { tag("sPLT"), Before::Data, true },     { tag("tIME"), Before::Anywhere },
    { tag("iTXt"), Before::Anywhere, true }, { tag("tEXt"), Before::Anywhere, true },
    { tag("zTXt"), Before::Anywhere, true },
};

constexpr auto find_rule(uint32_t kind) noexcept -> const AncillaryRule* {
    for (const auto& rule : ancillary_rules)
        if (rule.kind == kind) return &rule;
    return nullptr;
}

constexpr auto rule_bit(const AncillaryRule& rule) noexcept -> uint32_t {
    return uint32_t(1) << (&rule - ancillary_rules);
}

auto check_ancillary(uint32_t      kind,
                     ChunkLocation location,
                     bool          palette_precedes,
                     bool          has_palette,
                     uint32_t&     seen) -> PngResult<empty> {
    auto rule = find_rule(kind);
    if (! rule) return Ok(empty {});
    auto bit = rule_bit(*rule);
    if (((seen & bit) != 0 && ! rule->repeatable) ||
        (rule->before != Before::Anywhere && location == ChunkLocation::AfterData) ||
        (rule->before == Before::Palette && palette_precedes) ||
        (kind == tag("hIST") && ! palette_precedes) ||
        (kind == tag("bKGD") && has_palette && ! palette_precedes))
        return Err(Error::InvalidData());
    seen |= bit;
    return Ok(empty {});
}

auto append(Vec<u8>& output, slice<u8> bytes) -> PngResult<empty> {
    if (output.try_reserve(bytes.len()).is_err()) return Err(Error::Allocation());
    output.extend_from_slice(bytes);
    return Ok(empty {});
}

constexpr auto permits_palette(ColorType color) noexcept -> bool {
    return color == ColorType::Indexed || color == ColorType::Rgb || color == ColorType::Rgba;
}

auto palette_count_valid(const Header& header, usize count) noexcept -> bool {
    auto maximum =
        header.color_type == ColorType::Indexed ? 1u << header.bit_depth.to_primitive() : 256u;
    return permits_palette(header.color_type) && count > usize(0) && count <= usize(maximum);
}

auto transparent_color_valid(const Header& header, const TransparentColor& color) noexcept -> bool {
    auto max = (1u << header.bit_depth.to_primitive()) - 1u;
    if (color.red.to_primitive() > max) return false;
    return header.color_type == ColorType::Grayscale ||
           (header.color_type == ColorType::Rgb && color.green.to_primitive() <= max &&
            color.blue.to_primitive() <= max);
}

auto read_palette(Image& image, slice<u8> bytes) -> PngResult<empty> {
    auto count = bytes.len() / usize(3);
    if (count * usize(3) != bytes.len() || ! palette_count_valid(image.header, count))
        return Err(Error::InvalidData());
    if (image.palette.try_reserve_exact(count).is_err()) return Err(Error::Allocation());
    for (usize i {}; i < bytes.len(); i += usize(3))
        image.palette.push({ bytes[i], bytes[i + usize(1)], bytes[i + usize(2)] });
    return Ok(empty {});
}

auto read_transparency(Image& image, slice<u8> bytes) -> PngResult<empty> {
    switch (image.header.color_type) {
    case ColorType::Indexed:
        if (image.palette.is_empty() || bytes.len() > image.palette.len())
            return Err(Error::InvalidData());
        return append(image.palette_alpha, bytes);
    case ColorType::Grayscale:
    case ColorType::Rgb: {
        auto rgb = image.header.color_type == ColorType::Rgb;
        if (bytes.len() != usize(rgb ? 6 : 2)) return Err(Error::InvalidData());
        auto             mask = u16((1u << image.header.bit_depth.to_primitive()) - 1u);
        TransparentColor color { read_u16(bytes, usize(0)) & mask, {}, {} };
        if (rgb) {
            color.green = read_u16(bytes, usize(2)) & mask;
            color.blue  = read_u16(bytes, usize(4)) & mask;
        }
        image.transparent_color = Some(color);
        return Ok(empty {});
    }
    default: return Err(Error::InvalidData());
    }
}

auto validate_indices(const Image& image, const Layout& layout) -> PngResult<empty> {
    if (image.header.color_type != ColorType::Indexed) return Ok(empty {});
    auto depth = image.header.bit_depth.to_primitive();
    auto size  = image.palette.len().to_primitive();
    if (size == (1u << depth)) return Ok(empty {});
    auto width  = image.header.width.to_primitive();
    auto height = image.header.height.to_primitive();
    auto bytes  = image.pixels.as_slice().as_raw_ptr();
    for (rstd::size_t y = 0; y < height; ++y) {
        auto row = bytes + y * layout.row_bytes.to_primitive();
        for (rstd::size_t x = 0; x < width; ++x)
            if (packed_sample(row, x, depth) >= size) return Err(Error::InvalidData());
    }
    return Ok(empty {});
}

class PngWriter {
    Vec<u8> bytes_;
    usize   maximum_;

public:
    explicit PngWriter(usize maximum): maximum_(maximum) {}

    auto start() -> PngResult<empty> {
        if (maximum_ < signature.as_slice().len()) return Err(Error::LimitExceeded());
        return append(bytes_, signature.as_slice());
    }

    auto chunk(uint32_t kind, slice<u8> payload) -> PngResult<empty> {
        auto remaining = maximum_ - bytes_.len();
        if (payload.len() > usize(max_chunk_length) || remaining < usize(12) ||
            payload.len() > remaining - usize(12))
            return Err(Error::LimitExceeded());
        if (bytes_.try_reserve(payload.len() + usize(12)).is_err()) return Err(Error::Allocation());
        put_u32(bytes_, static_cast<uint32_t>(payload.len().to_primitive()));
        auto name = chunk_name(kind);
        auto crc  = licrypto::Crc32Ieee::make();
        crc.update(name.as_slice());
        crc.update(payload);
        bytes_.extend_from_slice(name.as_slice());
        bytes_.extend_from_slice(payload);
        put_u32(bytes_, crc.value().to_primitive());
        return Ok(empty {});
    }

    auto into_bytes() && -> Vec<u8> { return rstd::move(bytes_); }
};

auto write_ancillary(PngWriter& writer, const Image& image, ChunkLocation location)
    -> PngResult<empty> {
    for (const auto& chunk : image.ancillary) {
        if (chunk.location != location) continue;
        auto result = writer.chunk(read_u32(chunk.type.as_slice(), usize()), chunk.data.as_slice());
        if (result.is_err()) return Err(result.unwrap_err());
    }
    return Ok(empty {});
}

auto write_palette(PngWriter& writer, const Image& image) -> PngResult<empty> {
    if (image.palette.is_empty()) return Ok(empty {});
    array<u8, 768> data;
    usize          position {};
    for (const auto& color : image.palette) {
        data[position++] = color.red;
        data[position++] = color.green;
        data[position++] = color.blue;
    }
    return writer.chunk(tag("PLTE"), subspan(data.as_slice(), usize(), position));
}

auto write_transparency(PngWriter& writer, const Image& image) -> PngResult<empty> {
    if (! image.palette_alpha.is_empty())
        return writer.chunk(tag("tRNS"), image.palette_alpha.as_slice());
    if (image.transparent_color.is_none()) return Ok(empty {});
    auto    color = *image.transparent_color;
    Vec<u8> data;
    if (data.try_reserve_exact(usize(6)).is_err()) return Err(Error::Allocation());
    put_u16(data, color.red);
    if (image.header.color_type == ColorType::Rgb) {
        put_u16(data, color.green);
        put_u16(data, color.blue);
    }
    return writer.chunk(tag("tRNS"), data.as_slice());
}

auto validate_sample_layout(const Image& image, const Layout& layout) -> PngResult<empty> {
    const auto& header = image.header;
    if (image.pixels.len() != layout.pixel_bytes ||
        (header.color_type == ColorType::Indexed && image.palette.is_empty()) ||
        (! image.palette.is_empty() && ! palette_count_valid(header, image.palette.len())) ||
        (! image.palette_alpha.is_empty() && (header.color_type != ColorType::Indexed ||
                                              image.palette_alpha.len() > image.palette.len())) ||
        (image.transparent_color.is_some() &&
         ! transparent_color_valid(header, *image.transparent_color)))
        return Err(Error::InvalidData());
    return Ok(empty {});
}

auto validate_image(const Image& image, const Layout& layout) -> PngResult<empty> {
    auto samples = validate_sample_layout(image, layout);
    if (samples.is_err()) return Err(samples.unwrap_err());
    uint32_t seen = 0;
    for (const auto& chunk : image.ancillary) {
        auto kind = read_u32(chunk.type.as_slice(), usize());
        if (! valid_name(kind) || ! is_ancillary(kind) || is_animation(kind) ||
            kind == tag("tRNS") ||
            static_cast<unsigned>(chunk.location) > static_cast<unsigned>(ChunkLocation::AfterData))
            return Err(Error::InvalidData());
        auto has_palette = ! image.palette.is_empty();
        auto checked =
            check_ancillary(kind,
                            chunk.location,
                            has_palette && chunk.location != ChunkLocation::BeforePalette,
                            has_palette,
                            seen);
        if (checked.is_err()) return Err(checked.unwrap_err());
    }
    if (! can_rewrite(image)) return Err(Error::UnsupportedChunk());
    return validate_indices(image, layout);
}
} // namespace

auto can_rewrite(const Image& image) noexcept -> bool {
    for (const auto& chunk : image.ancillary) {
        auto kind = read_u32(chunk.type.as_slice(), usize());
        if (uses_reserved_bit(kind) || (! find_rule(kind) && ! is_safe_to_copy(kind))) return false;
    }
    return true;
}

auto Decoder::open(slice<u8> input, DecodeLimits limits) -> PngResult<Decoder> {
    if (input.len() > limits.max_input_bytes) return Err(Error::LimitExceeded());
    if (input.len() < signature.as_slice().len()) return Err(Error::UnexpectedEof());
    if (subspan(input, usize(), usize(8)) != signature.as_slice()) return Err(Error::InvalidData());
    if (limits.max_chunks == usize()) return Err(Error::LimitExceeded().at(usize(8)));

    usize position(8);
    auto  first = next_chunk(input, position);
    if (first.is_err()) return Err(first.unwrap_err());
    auto ihdr = first.unwrap();
    if (ihdr.kind != tag("IHDR") || ihdr.data.len() != usize(13) || ihdr.data[usize(10)] != u8(0) ||
        ihdr.data[usize(11)] != u8(0))
        return Err(Error::InvalidData().at(usize(8)));

    Decoder decoder;
    auto&   image = decoder.image_;
    image.header  = { u32(read_u32(ihdr.data, usize(0))),
                      u32(read_u32(ihdr.data, usize(4))),
                      static_cast<ColorType>(ihdr.data[usize(9)].to_primitive()),
                      ihdr.data[usize(8)],
                      static_cast<Interlace>(ihdr.data[usize(12)].to_primitive()) };
    auto layout   = make_layout(image.header, limits.max_image_bytes);
    if (layout.is_err()) return Err(rstd::move(layout.unwrap_err()).at(usize(8)));
    decoder.layout_         = layout.unwrap();
    bool     seen_trns      = false;
    bool     ended_data     = false;
    uint32_t seen_ancillary = 0;

    for (usize count(1); count < limits.max_chunks; ++count) {
        auto start = position;
        auto next  = next_chunk(input, position);
        if (next.is_err()) return Err(next.unwrap_err());
        auto [kind, data] = next.unwrap();
        auto has_data     = ! decoder.data_.is_empty();
        auto has_palette  = ! image.palette.is_empty();
        ended_data |= has_data && kind != tag("IDAT");
        switch (kind) {
        case tag("IEND"):
            if (! has_data || ! data.is_empty() || position != input.len())
                return Err(Error::InvalidData().at(start));
            return Ok(rstd::move(decoder));
        case tag("IDAT"):
            if (ended_data || (image.header.color_type == ColorType::Indexed && ! has_palette))
                return Err(Error::InvalidData().at(start));
            if (decoder.data_.try_reserve(usize(1)).is_err())
                return Err(Error::Allocation().at(start));
            decoder.data_.push({ data, start + usize(8) });
            break;
        case tag("PLTE"): {
            if (has_data || has_palette || seen_trns ||
                (seen_ancillary & rule_bit(*find_rule(tag("bKGD")))))
                return Err(Error::InvalidData().at(start));
            auto read = read_palette(image, data);
            if (read.is_err()) return Err(rstd::move(read.unwrap_err()).at(start));
            break;
        }
        case tag("tRNS"): {
            if (has_data || seen_trns) return Err(Error::InvalidData().at(start));
            auto read = read_transparency(image, data);
            if (read.is_err()) return Err(rstd::move(read.unwrap_err()).at(start));
            seen_trns = true;
            break;
        }
        case tag("IHDR"): return Err(Error::InvalidData().at(start));
        case tag("acTL"):
            if (has_data || decoder.animated_ || data.len() != usize(8) ||
                read_u32(data, usize()) == 0)
                return Err(Error::InvalidData().at(start));
            decoder.animated_ = true;
            break;
        case tag("fcTL"):
        case tag("fdAT"):
            if (decoder.animated_) break;
            [[fallthrough]];
        default: {
            if (! is_ancillary(kind)) return Err(Error::UnsupportedChunk().at(start));
            auto location = has_data      ? ChunkLocation::AfterData
                            : has_palette ? ChunkLocation::BeforeData
                                          : ChunkLocation::BeforePalette;
            auto checked =
                check_ancillary(kind,
                                location,
                                has_palette,
                                has_palette || image.header.color_type == ColorType::Indexed,
                                seen_ancillary);
            if (checked.is_err()) return Err(rstd::move(checked.unwrap_err()).at(start));
            Chunk chunk { chunk_name(kind), {}, location };
            auto  copied = append(chunk.data, data);
            if (copied.is_err() || image.ancillary.try_reserve(usize(1)).is_err())
                return Err(Error::Allocation().at(start));
            image.ancillary.push(rstd::move(chunk));
            break;
        }
        }
    }
    return Err(Error::LimitExceeded().at(position));
}

auto Decoder::decode() && -> PngResult<Image> {
    if (consumed_ || data_.is_empty()) return Err(Error::InvalidState());
    consumed_ = true;
    if (animated_) return Err(Error::UnsupportedAnimation());
    auto size  = layout_.inflated_bytes;
    auto codec = licompto::ZlibDecoder::make({ { u64(size.to_primitive()) } });
    if (codec.is_err()) return Err(Error::Codec(codec.unwrap_err()));
    auto    decoder = codec.unwrap();
    Vec<u8> filtered;
    if (filtered.try_reserve_exact(size).is_err()) return Err(Error::Allocation());
    filtered.resize(size, u8(0));
    usize written {};
    bool  finished = false;
    for (usize i {}; i < data_.len(); ++i) {
        const auto& part = data_[i];
        auto        last = i + usize(1) == data_.len();
        if (finished) {
            if (! last && ! part.payload.is_empty())
                return Err(Error::InvalidData().at(part.offset));
            continue;
        }
        auto out = mut_ref<u8[]>::from_raw_parts(
            filtered.as_mut_slice().as_raw_ptr() + written.to_primitive(), size - written);
        auto step = decoder.process(
            part.payload, out, last ? licompto::InputEnd::End : licompto::InputEnd::More);
        if (step.is_err()) return Err(Error::Codec(step.unwrap_err()).at(part.offset));
        auto progress = step.unwrap();
        written += progress.written;
        switch (progress.status) {
        case licompto::StreamStatus::StreamEnd:
            if (! last && progress.consumed != part.payload.len())
                return Err(Error::InvalidData().at(part.offset + progress.consumed));
            finished = true;
            break;
        case licompto::StreamStatus::NeedInput: break;
        default: return Err(Error::InvalidData().at(part.offset + progress.consumed));
        }
    }
    if (! finished || written != size) return Err(Error::InvalidData());
    auto unpacked = unpack_scanlines(image_.header, layout_, filtered.as_slice());
    if (unpacked.is_err()) return Err(unpacked.unwrap_err());
    image_.pixels = unpacked.unwrap();
    auto indices  = validate_indices(image_, layout_);
    if (indices.is_err()) return Err(indices.unwrap_err());
    return Ok(rstd::move(image_));
}

auto decode(slice<u8> input, DecodeLimits limits) -> PngResult<Image> {
    auto opened = Decoder::open(input, limits);
    if (opened.is_err()) return Err(opened.unwrap_err());
    return rstd::move(opened.unwrap()).decode();
}

auto encode(const Image& image, EncodeOptions options) -> PngResult<Vec<u8>> {
    if (options.idat_chunk_bytes == u32(0) || options.idat_chunk_bytes > u32(max_chunk_length))
        return Err(Error::InvalidData());
    auto geometry = make_layout(image.header, usize(~rstd::size_t(0)));
    if (geometry.is_err()) return Err(geometry.unwrap_err());
    auto layout = geometry.unwrap();
    auto valid  = validate_image(image, layout);
    if (valid.is_err()) return Err(valid.unwrap_err());

    PngWriter writer(options.max_output_bytes);
    auto      started = writer.start();
    if (started.is_err()) return Err(started.unwrap_err());
    const auto& header = image.header;
    Vec<u8>     ihdr;
    if (ihdr.try_reserve_exact(usize(13)).is_err()) return Err(Error::Allocation());
    put_u32(ihdr, header.width.to_primitive());
    put_u32(ihdr, header.height.to_primitive());
    ihdr.push(u8(header.bit_depth));
    ihdr.push(u8(static_cast<unsigned>(header.color_type)));
    ihdr.push(u8(0));
    ihdr.push(u8(0));
    ihdr.push(u8(static_cast<unsigned>(header.interlace)));
    auto header_written = writer.chunk(tag("IHDR"), ihdr.as_slice());
    if (header_written.is_err()) return Err(header_written.unwrap_err());
    auto before_palette = write_ancillary(writer, image, ChunkLocation::BeforePalette);
    if (before_palette.is_err()) return Err(before_palette.unwrap_err());
    auto palette = write_palette(writer, image);
    if (palette.is_err()) return Err(palette.unwrap_err());
    auto transparency = write_transparency(writer, image);
    if (transparency.is_err()) return Err(transparency.unwrap_err());
    auto before_data = write_ancillary(writer, image, ChunkLocation::BeforeData);
    if (before_data.is_err()) return Err(before_data.unwrap_err());

    auto filtered = pack_scanlines(image, layout, options.filter);
    if (filtered.is_err()) return Err(filtered.unwrap_err());
    auto rows       = filtered.unwrap();
    auto compressed = licompto::compress<licompto::ZlibEncoder>(
        rows.as_slice(),
        { .compression      = options.compression,
          .max_output_bytes = u64(options.max_output_bytes.to_primitive()) });
    if (compressed.is_err()) {
        auto cause = compressed.unwrap_err();
        if (cause.is_LimitExceeded()) return Err(Error::LimitExceeded());
        return Err(Error::Codec(rstd::move(cause)));
    }
    auto data  = compressed.unwrap();
    auto limit = usize(options.idat_chunk_bytes.to_primitive());
    for (usize position {}; position < data.len();) {
        auto remaining = data.len() - position;
        auto length    = remaining < limit ? remaining : limit;
        auto written   = writer.chunk(tag("IDAT"), subspan(data.as_slice(), position, length));
        if (written.is_err()) return Err(written.unwrap_err());
        position += length;
    }
    auto after_data = write_ancillary(writer, image, ChunkLocation::AfterData);
    if (after_data.is_err()) return Err(after_data.unwrap_err());
    auto ended = writer.chunk(tag("IEND"), {});
    if (ended.is_err()) return Err(ended.unwrap_err());
    return Ok(rstd::move(writer).into_bytes());
}
namespace
{
auto expanded_format(bool gray, bool alpha, unsigned depth) noexcept -> licolor::PixelFormat {
    using licolor::PixelFormat;
    if (depth == 16) {
        if (gray) return alpha ? PixelFormat::GrayAlpha16 : PixelFormat::Gray16;
        return alpha ? PixelFormat::Rgba16 : PixelFormat::Rgb16;
    }
    if (gray) return alpha ? PixelFormat::GrayAlpha8 : PixelFormat::Gray8;
    return alpha ? PixelFormat::Rgba8 : PixelFormat::Rgb8;
}

auto pixel_buffer_error(licolor::PixelError error) -> Error {
    switch (error) {
    case licolor::PixelError::Allocation: return Error::Allocation();
    case licolor::PixelError::LimitExceeded: return Error::LimitExceeded();
    default: return Error::InvalidData();
    }
}

void expand_indexed(const Image& image, const Layout& layout, licolor::PixelBuffer& output) {
    bool  alpha  = ! image.palette_alpha.is_empty();
    auto  width  = image.header.width.to_primitive();
    auto  height = image.header.height.to_primitive();
    auto  depth  = image.header.bit_depth.to_primitive();
    auto* input  = image.pixels.as_slice().as_raw_ptr();
    auto* pixels = output.bytes_mut().as_raw_ptr();
    for (rstd::size_t y = 0; y < height; ++y) {
        auto* row = input + y * layout.row_bytes.to_primitive();
        for (rstd::size_t x = 0; x < width; ++x) {
            auto        index = usize(packed_sample(row, x, depth));
            const auto& color = image.palette[index];
            *pixels++         = static_cast<rstd::byte>(color.red.to_primitive());
            *pixels++         = static_cast<rstd::byte>(color.green.to_primitive());
            *pixels++         = static_cast<rstd::byte>(color.blue.to_primitive());
            if (alpha) {
                auto value =
                    index < image.palette_alpha.len() ? image.palette_alpha[index] : u8(255);
                *pixels++ = static_cast<rstd::byte>(value.to_primitive());
            }
        }
    }
}

void expand_direct(const Image&          image,
                   const Layout&         layout,
                   licolor::PixelBuffer& output,
                   unsigned              target_depth) {
    auto depth       = unsigned(image.header.bit_depth.to_primitive());
    auto transparent = image.transparent_color.is_some();
    if (depth == target_depth && ! transparent) {
        rstd::mem::memcpy(output.bytes_mut().as_raw_ptr(),
                          image.pixels.as_slice().as_raw_ptr(),
                          layout.pixel_bytes);
        return;
    }
    auto  gray     = is_grayscale(image.header.color_type);
    auto  channels = gray ? 1u : 3u;
    auto  stride   = usize(output.stride()).to_primitive();
    auto  scale    = sample_max(target_depth) / sample_max(depth);
    auto  width    = image.header.width.to_primitive();
    auto  height   = image.header.height.to_primitive();
    auto* input    = image.pixels.as_slice().as_raw_ptr();
    auto* pixels   = output.bytes_mut().as_raw_ptr();
    for (rstd::size_t y = 0; y < height; ++y) {
        auto* row    = input + y * layout.row_bytes.to_primitive();
        auto* target = pixels + y * stride;
        for (rstd::size_t x = 0; x < width; ++x) {
            auto read  = x * channels;
            auto write = x * (channels + unsigned(transparent));
            auto r     = read_sample(row, read, depth);
            write_sample(target, write, target_depth, r * scale);
            auto matches = transparent && image.transparent_color->red == u16(r);
            if (! gray) {
                auto g = read_sample(row, read + 1, depth);
                auto b = read_sample(row, read + 2, depth);
                write_sample(target, write + 1, target_depth, g * scale);
                write_sample(target, write + 2, target_depth, b * scale);
                matches = matches && image.transparent_color->green == u16(g) &&
                          image.transparent_color->blue == u16(b);
            }
            if (transparent)
                write_sample(
                    target, write + channels, target_depth, matches ? 0 : sample_max(target_depth));
        }
    }
}
} // namespace

auto to_pixels(const Image& image, usize max_output_bytes) -> PngResult<licolor::PixelBuffer> {
    auto geometry = make_layout(image.header, usize(~rstd::size_t(0)));
    if (geometry.is_err()) return Err(geometry.unwrap_err());
    auto layout = geometry.unwrap();
    auto valid  = validate_sample_layout(image, layout);
    if (valid.is_err()) return Err(valid.unwrap_err());
    auto indices = validate_indices(image, layout);
    if (indices.is_err()) return Err(indices.unwrap_err());

    auto color = image.header.color_type;
    auto alpha =
        has_alpha(color) || image.transparent_color.is_some() || ! image.palette_alpha.is_empty();
    auto depth  = image.header.bit_depth == u8(16) ? 16u : 8u;
    auto format = expanded_format(is_grayscale(color), alpha, depth);
    auto pixels = licolor::PixelBuffer::make(
        image.header.width, image.header.height, format, max_output_bytes);
    if (pixels.is_err()) return Err(pixel_buffer_error(pixels.unwrap_err()));
    auto output = pixels.unwrap();
    if (color == ColorType::Indexed)
        expand_indexed(image, layout, output);
    else
        expand_direct(image, layout, output, depth);
    return Ok(rstd::move(output));
}
} // namespace lipng
