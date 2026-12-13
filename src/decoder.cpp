module lipng;
import :chunks;
import :decode_common;
import :decoder;
import :idat_encoder;
import :scanlines;
import :wire;
import licrypto;

using namespace rstd::prelude;
using rstd::uint32_t;

namespace lipng
{
auto matches_signature(slice<u8> input) noexcept -> bool {
    return input.len() >= png_signature.as_slice().len() &&
           input.subslice(usize(), png_signature.as_slice().len()) == png_signature.as_slice();
}

auto chunk_name(uint32_t kind) noexcept -> array<u8, 4> {
    return { u8(kind >> 24), u8((kind >> 16) & 255u), u8((kind >> 8) & 255u), u8(kind & 255u) };
}

namespace
{

auto subspan(slice<u8> bytes, usize start, usize length) noexcept -> slice<u8> {
    return bytes.subslice(start, length);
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
    auto header = chunk_header(subspan(bytes, start, usize(8)), start);
    if (header.is_err()) return Err(header.unwrap_err());
    auto [kind, length] = header.unwrap();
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

struct MatchedRule {
    uint32_t bit;
    Before   before;
    bool     repeatable;
};

auto find_rule(uint32_t kind) noexcept -> Option<MatchedRule> {
    uint32_t bit = 1;
    for (const auto& rule : ancillary_rules) {
        if (rule.kind == kind) return Some(MatchedRule { bit, rule.before, rule.repeatable });
        bit <<= 1;
    }
    return None();
}

auto check_ancillary(uint32_t      kind,
                     ChunkLocation location,
                     bool          palette_precedes,
                     bool          has_palette,
                     uint32_t&     seen) -> PngResult<empty> {
    auto rule = find_rule(kind);
    if (rule.is_none()) return Ok(empty {});
    if (((seen & rule->bit) != 0 && ! rule->repeatable) ||
        (rule->before != Before::Anywhere && location == ChunkLocation::AfterData) ||
        (rule->before == Before::Palette && palette_precedes) ||
        (kind == tag("hIST") && ! palette_precedes) ||
        (kind == tag("bKGD") && has_palette && ! palette_precedes))
        return Err(Error::InvalidData());
    seen |= rule->bit;
    return Ok(empty {});
}

auto append(auto& output, slice<u8> bytes) -> PngResult<empty> {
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

} // namespace

auto validate_indices(const Image& image, const Layout& layout) -> PngResult<empty> {
    if (image.header.color_type != ColorType::Indexed) return Ok(empty {});
    auto bytes = image.pixels.as_slice();
    for (usize start {}; start < bytes.len(); start += layout.row_bytes) {
        auto valid = validate_row_indices(
            image, subspan(bytes, start, layout.row_bytes), image.header.width.to_primitive());
        if (valid.is_err()) return valid;
    }
    return Ok(empty {});
}

namespace
{
class PngWriter {
    Vec<u8> bytes_;
    usize   maximum_;

public:
    explicit PngWriter(usize maximum): maximum_(maximum) {}

    auto start() -> PngResult<empty> {
        if (maximum_ < png_signature.as_slice().len()) return Err(Error::LimitExceeded());
        return append(bytes_, png_signature.as_slice());
    }

    auto chunk(uint32_t kind, slice<u8> payload) -> PngResult<empty> {
        auto remaining = maximum_ - bytes_.len();
        if (payload.len() > usize(png_max_chunk_length) || remaining < usize(12) ||
            payload.len() > remaining - usize(12))
            return Err(Error::LimitExceeded());
        if (bytes_.try_reserve(payload.len() + usize(12)).is_err()) return Err(Error::Allocation());
        const auto frame = frame_chunk(kind, payload);
        bytes_.extend_from_slice(frame.prefix.as_slice());
        bytes_.extend_from_slice(payload);
        bytes_.extend_from_slice(frame.checksum.as_slice());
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

auto collect_chunk(const limediameta::Metadata& metadata, uint32_t kind, slice<u8> body)
    -> PngResult<empty> {
    using limediameta::PacketKind;
    PacketKind packet;
    if (kind == tag("eXIf"))
        packet = PacketKind::Exif;
    else if (kind == tag("iTXt") && metadata.wants(PacketKind::Xmp) &&
             body.len() >= xmp_prefix.len() &&
             body.subslice(usize(), xmp_prefix.len()) == xmp_prefix) {
        packet = PacketKind::Xmp;
        body   = body.subslice(xmp_prefix.len(), body.len() - xmp_prefix.len());
    } else
        return Ok(empty {});
    auto stored = metadata.store(packet, body);
    if (stored.is_err())
        return Err(stored.unwrap_err() == limediameta::Error::Allocation ? Error::Allocation()
                                                                         : Error::LimitExceeded());
    return Ok(empty {});
}

auto Image::exif(
    limediameta::Limits limits) const& -> limediameta::MetaResult<Option<limediameta::Exif>> {
    for (const auto& chunk : ancillary) {
        if (read_u32(chunk.type.as_slice(), usize()) != tag("eXIf")) continue;
        auto parsed =
            limediameta::Exif::parse(chunk.data.as_slice(), limits, ancillary.allocator().clone());
        if (parsed.is_err()) return Err(parsed.unwrap_err());
        return Ok(Some(parsed.unwrap()));
    }
    return Ok(Option<limediameta::Exif> {});
}

auto Image::set_exif(const limediameta::Exif& exif) -> PngResult<empty> {
    if (exif.bytes().is_empty()) return Err(Error::InvalidData());
    if (exif.bytes().len() > usize(png_max_chunk_length)) return Err(Error::LimitExceeded());
    PngBuffer<u8> data(ancillary.allocator().clone());
    auto          copied = append(data, exif.bytes());
    if (copied.is_err()) return copied;
    for (auto& chunk : ancillary) {
        if (read_u32(chunk.type.as_slice(), usize()) != tag("eXIf")) continue;
        chunk.data = rstd::move(data);
        return Ok(empty {});
    }
    if (ancillary.try_reserve(usize(1)).is_err()) return Err(Error::Allocation());
    ancillary.push({ chunk_name(tag("eXIf")), rstd::move(data), ChunkLocation::BeforeData });
    return Ok(empty {});
}

auto chunk_header(slice<u8> prefix, usize offset) -> PngResult<ChunkHeader> {
    auto count = read_u32(prefix, usize());
    auto kind  = read_u32(prefix, usize(4));
    if (count > png_max_chunk_length || ! valid_name(kind))
        return Err(Error::InvalidData().at(offset));
    return Ok(ChunkHeader { kind, usize(count) });
}

auto read_header(Image& image, ChunkHeader chunk, slice<u8> payload, DecodeLimits limits)
    -> PngResult<Layout> {
    if (chunk.kind != tag("IHDR") || payload.len() != usize(13) || payload[usize(10)] != u8(0) ||
        payload[usize(11)] != u8(0))
        return Err(Error::InvalidData());
    image.header = { u32(read_u32(payload, usize(0))),
                     u32(read_u32(payload, usize(4))),
                     static_cast<ColorType>(payload[usize(9)].to_primitive()),
                     payload[usize(8)],
                     static_cast<Interlace>(payload[usize(12)].to_primitive()) };
    return make_layout(image.header, limits.max_image_bytes);
}

auto accept_chunk(Image& image, ChunkOrder& order, ChunkHeader chunk, slice<u8> payload)
    -> PngResult<Option<ChunkLocation>> {
    auto [kind, size] = chunk;
    auto has_palette  = ! image.palette.is_empty();
    order.ended_data |= order.saw_data && kind != tag("IDAT");
    switch (kind) {
    case tag("IEND"):
        if (! order.saw_data || size != usize()) return Err(Error::InvalidData());
        return Ok(None());
    case tag("IDAT"):
        if (order.ended_data || (image.header.color_type == ColorType::Indexed && ! has_palette))
            return Err(Error::InvalidData());
        order.saw_data = true;
        return Ok(None());
    case tag("PLTE"): {
        if (order.saw_data || has_palette || order.transparency ||
            (order.ancillary & find_rule(tag("bKGD"))->bit))
            return Err(Error::InvalidData());
        auto read = read_palette(image, payload);
        if (read.is_err()) return Err(read.unwrap_err());
        return Ok(None());
    }
    case tag("tRNS"): {
        if (order.saw_data || order.transparency) return Err(Error::InvalidData());
        auto read = read_transparency(image, payload);
        if (read.is_err()) return Err(read.unwrap_err());
        order.transparency = true;
        return Ok(None());
    }
    case tag("IHDR"): return Err(Error::InvalidData());
    case tag("acTL"):
        if (order.saw_data || image.header.animated || payload.len() != usize(8) ||
            read_u32(payload, usize()) == 0)
            return Err(Error::InvalidData());
        image.header.animated = true;
        return Ok(None());
    case tag("fcTL"):
    case tag("fdAT"):
        if (image.header.animated) return Ok(None());
        [[fallthrough]];
    default: {
        if (! is_ancillary(kind)) return Err(Error::UnsupportedChunk());
        auto location = order.saw_data ? ChunkLocation::AfterData
                        : has_palette  ? ChunkLocation::BeforeData
                                       : ChunkLocation::BeforePalette;
        auto checked = check_ancillary(kind,
                                       location,
                                       has_palette,
                                       has_palette || image.header.color_type == ColorType::Indexed,
                                       order.ancillary);
        if (checked.is_err()) return Err(checked.unwrap_err());
        if (kind == tag("sRGB")) {
            if (payload.len() != usize(1) || payload[usize()] > u8(3))
                return Err(Error::InvalidData());
            image.header.srgb = true;
        } else if (kind == tag("iCCP")) {
            image.header.has_icc_profile = true;
        } else if (kind == tag("gAMA") || kind == tag("cHRM")) {
            image.header.has_gamma_or_chromaticities = true;
        }
        return Ok(Some(location));
    }
    }
}

namespace
{
template<unsigned Depth>
constexpr auto max_packed_index = [] {
    array<unsigned char, 256> table {};
    constexpr auto            mask = (1u << Depth) - 1;
    for (unsigned byte = 0; byte < 256; ++byte) {
        unsigned largest = 0;
        for (unsigned shift = 0; shift < 8; shift += Depth)
            largest = rstd::cmp::max(largest, (byte >> shift) & mask);
        table[usize(byte)] = static_cast<unsigned char>(largest);
    }
    return table;
}();

template<unsigned Depth>
auto check_packed_indices(slice<u8> row, rstd::size_t width, usize palette_size)
    -> PngResult<empty> {
    constexpr unsigned samples_per_byte = 8 / Depth;
    const auto         full             = width / samples_per_byte;
    const auto         limit            = palette_size.to_primitive();
    const auto         largest          = [](unsigned byte) -> unsigned {
        if constexpr (Depth == 8)
            return byte;
        else
            return max_packed_index<Depth>[usize(byte)];
    };
    // The validated layout guarantees the full bytes and any partial last byte.
    [[unsafe]] {
        const auto* input = reinterpret_cast<const unsigned char*>(row.as_raw_ptr());
        for (rstd::size_t i = 0; i < full; ++i)
            if (largest(input[i]) >= limit) return Err(Error::InvalidData());
        if constexpr (Depth != 8) {
            const auto tail = width % samples_per_byte;
            if (tail != 0 && largest(input[full] >> ((samples_per_byte - tail) * Depth)) >= limit)
                return Err(Error::InvalidData());
        }
    }
    return Ok(empty {});
}
} // namespace

auto validate_row_indices(const Image& image, slice<u8> row, rstd::size_t width)
    -> PngResult<empty> {
    if (image.header.color_type != ColorType::Indexed) return Ok(empty {});
    auto depth = image.header.bit_depth.to_primitive();
    auto size  = image.palette.len();
    if (size == usize(1u << depth)) return Ok(empty {});
    switch (depth) {
    case 1: return check_packed_indices<1>(row, width, size);
    case 2: return check_packed_indices<2>(row, width, size);
    case 4: return check_packed_indices<4>(row, width, size);
    case 8: return check_packed_indices<8>(row, width, size);
    default: return Err(Error::InvalidData());
    }
}

auto can_rewrite(const Image& image) noexcept -> bool {
    for (const auto& chunk : image.ancillary) {
        auto kind = read_u32(chunk.type.as_slice(), usize());
        if (uses_reserved_bit(kind) || (find_rule(kind).is_none() && ! is_safe_to_copy(kind)))
            return false;
    }
    return true;
}

auto Decoder::open(slice<u8> input, DecodeLimits limits) -> PngResult<Decoder> {
    if (input.len() > limits.max_input_bytes) return Err(Error::LimitExceeded());
    if (input.len() < png_signature.as_slice().len()) return Err(Error::UnexpectedEof());
    if (! matches_signature(input)) return Err(Error::InvalidData());
    if (limits.max_chunks == usize()) return Err(Error::LimitExceeded().at(usize(8)));

    usize position(8);
    auto  first = next_chunk(input, position);
    if (first.is_err()) return Err(first.unwrap_err());
    auto    ihdr = first.unwrap();
    Decoder decoder;
    auto&   image  = decoder.image_;
    auto    layout = read_header(image, { ihdr.kind, ihdr.data.len() }, ihdr.data, limits);
    if (layout.is_err()) return Err(rstd::move(layout.unwrap_err()).at(usize(8)));
    decoder.layout_ = layout.unwrap();
    ChunkOrder order;

    for (usize count(1); count < limits.max_chunks; ++count) {
        auto start = position;
        auto next  = next_chunk(input, position);
        if (next.is_err()) return Err(next.unwrap_err());
        auto [kind, data] = next.unwrap();
        auto accepted     = accept_chunk(image, order, { kind, data.len() }, data);
        if (accepted.is_err()) return Err(rstd::move(accepted.unwrap_err()).at(start));
        if (kind == tag("IEND")) {
            if (limits.require_eof && position != input.len())
                return Err(Error::InvalidData().at(start));
            return Ok(rstd::move(decoder));
        }
        if (kind == tag("IDAT")) {
            if (decoder.data_.try_reserve(usize(1)).is_err())
                return Err(Error::Allocation().at(start));
            decoder.data_.push({ data, start + usize(8) });
        }
        auto location = accepted.unwrap();
        if (location.is_some()) {
            auto collected = collect_chunk(limits.metadata, kind, data);
            if (collected.is_err()) return Err(rstd::move(collected.unwrap_err()).at(start));
            Chunk chunk { chunk_name(kind), {}, location.unwrap() };
            auto  copied = append(chunk.data, data);
            if (copied.is_err() || image.ancillary.try_reserve(usize(1)).is_err())
                return Err(Error::Allocation().at(start));
            image.ancillary.push(rstd::move(chunk));
        }
    }
    return Err(Error::LimitExceeded().at(position));
}

auto Decoder::decode() && -> PngResult<Image> {
    if (consumed_ || data_.is_empty()) return Err(Error::InvalidState());
    consumed_ = true;
    if (is_animated()) return Err(Error::UnsupportedAnimation());
    auto size  = layout_.inflated_bytes;
    auto codec = licompto::ZlibDecoder::make({ { u64(size.to_primitive()) } });
    if (codec.is_err()) return Err(Error::Codec(codec.unwrap_err()));
    auto  decoder = codec.unwrap();
    usize chunk {};
    usize offset {};
    bool  finished = false;
    auto  inflate  = [&](mut_ref<u8[]> output) -> PngResult<usize> {
        while (! finished && chunk < data_.len()) {
            const auto& part  = data_[chunk];
            const auto  last  = chunk + usize(1) == data_.len();
            auto        input = part.payload.subslice(offset, part.payload.len() - offset);
            auto        step  = decoder.process(
                input, output, last ? licompto::InputEnd::End : licompto::InputEnd::More);
            if (step.is_err()) return Err(Error::Codec(step.unwrap_err()).at(part.offset));
            const auto progress = step.unwrap();
            offset += progress.consumed;
            switch (progress.status) {
            case licompto::StreamStatus::StreamEnd:
                if (! last && offset != part.payload.len())
                    return Err(Error::InvalidData().at(part.offset + offset));
                ++chunk;
                finished = true;
                break;
            case licompto::StreamStatus::NeedInput:
                ++chunk;
                offset = usize();
                break;
            case licompto::StreamStatus::NeedOutput:
                if (progress.written != usize()) return Ok(progress.written);
                [[fallthrough]];
            default: return Err(Error::InvalidData().at(part.offset + offset));
            }
            if (progress.written != usize()) return Ok(progress.written);
        }
        return Ok(usize());
    };
    auto read = [&](mut_ref<u8[]> output) -> PngResult<empty> {
        while (! output.is_empty()) {
            auto step = inflate(output);
            if (step.is_err()) return Err(step.unwrap_err());
            const auto written = step.unwrap();
            if (written == usize()) return Err(Error::InvalidData());
            output = output.subslice(written, output.len() - written);
        }
        return Ok(empty {});
    };
    auto finish = [&](usize) -> PngResult<empty> {
        auto extra = inflate({});
        if (extra.is_err()) return Err(extra.unwrap_err());
        if (! finished || extra.unwrap() != usize()) return Err(Error::InvalidData());
        for (; chunk + usize(1) < data_.len(); ++chunk) {
            const auto& part = data_[chunk];
            if (! part.payload.is_empty()) return Err(Error::InvalidData().at(part.offset));
        }
        return Ok(empty {});
    };
    auto allocate = [](PngBuffer<u8>& buffer, usize bytes) -> PngResult<empty> {
        if (! size_buffer(buffer, bytes)) return Err(Error::Allocation());
        return Ok(empty {});
    };
    auto unpacked = decode_scanlines(
        image_.header,
        layout_,
        {},
        allocate,
        [] {
            return usize::MAX;
        },
        read,
        finish);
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
    if (options.idat_chunk_bytes == u32(0) || options.idat_chunk_bytes > u32(png_max_chunk_length))
        return Err(Error::InvalidData());
    auto geometry = make_layout(image.header, usize(~rstd::size_t(0)));
    if (geometry.is_err()) return Err(geometry.unwrap_err());
    auto layout = geometry.unwrap();
    auto valid  = validate_image(image, layout);
    if (valid.is_err()) return Err(valid.unwrap_err());

    PngWriter writer(options.max_output_bytes);
    auto      started = writer.start();
    if (started.is_err()) return Err(started.unwrap_err());
    const auto ihdr           = header_payload(image.header);
    auto       header_written = writer.chunk(tag("IHDR"), ihdr.as_slice());
    if (header_written.is_err()) return Err(header_written.unwrap_err());
    auto before_palette = write_ancillary(writer, image, ChunkLocation::BeforePalette);
    if (before_palette.is_err()) return Err(before_palette.unwrap_err());
    auto palette = write_palette(writer, image);
    if (palette.is_err()) return Err(palette.unwrap_err());
    auto transparency = write_transparency(writer, image);
    if (transparency.is_err()) return Err(transparency.unwrap_err());
    auto before_data = write_ancillary(writer, image, ChunkLocation::BeforeData);
    if (before_data.is_err()) return Err(before_data.unwrap_err());

    if (static_cast<unsigned>(options.filter) > static_cast<unsigned>(Filter::Adaptive))
        return Err(Error::InvalidData());
    const auto limit = usize(options.idat_chunk_bytes.to_primitive());
    auto       made  = IdatEncoder::make(options, limit, rstd::min(limit, usize(16384)));
    if (made.is_err()) return Err(made.unwrap_err());
    auto idat = made.unwrap();
    auto emit = [&](slice<u8> payload) {
        return writer.chunk(tag("IDAT"), payload);
    };
    auto written = pack_scanlines(image, layout, options.filter, [&](slice<u8> row, bool last) {
        return idat.push(
            row, last ? licompto::EncodeAction::Finish : licompto::EncodeAction::Continue, emit);
    });
    if (written.is_err()) return Err(written.unwrap_err());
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

} // namespace

auto expanded_format(const Image& image) noexcept -> licolor::PixelFormat {
    auto color = image.header.color_type;
    auto alpha =
        has_alpha(color) || image.transparent_color.is_some() || ! image.palette_alpha.is_empty();
    auto depth = image.header.bit_depth == u8(16) ? 16u : 8u;
    return expanded_format(is_grayscale(color), alpha, depth);
}

void expand_row(const Image& image, slice<u8> row, rstd::size_t width, mut_ref<u8[]> output) {
    const auto depth = unsigned(image.header.bit_depth.to_primitive());
    const auto color = image.header.color_type;
    if (color == ColorType::Indexed) {
        const bool alpha = ! image.palette_alpha.is_empty();
        usize      target {};
        for (rstd::size_t x = 0; x < width; ++x) {
            const auto  index  = usize(packed_sample(row, x, depth));
            const auto& sample = image.palette[index];
            output[target++]   = sample.red;
            output[target++]   = sample.green;
            output[target++]   = sample.blue;
            if (alpha)
                output[target++] =
                    index < image.palette_alpha.len() ? image.palette_alpha[index] : u8(255);
        }
        return;
    }
    const auto target_depth = depth == 16 ? 16u : 8u;
    const auto transparent  = image.transparent_color.is_some();
    if (depth == target_depth && ! transparent) {
        rstd::slice_::copy_from_slice(output, row);
        return;
    }
    const auto gray     = is_grayscale(color);
    const auto channels = gray ? 1u : 3u;
    const auto scale    = sample_max(target_depth) / sample_max(depth);
    for (rstd::size_t x = 0; x < width; ++x) {
        const auto read  = x * channels;
        const auto write = x * (channels + unsigned(transparent));
        const auto r     = read_sample(row, read, depth);
        write_sample(output, write, target_depth, r * scale);
        auto matches = transparent && image.transparent_color->red == u16(r);
        if (! gray) {
            const auto g = read_sample(row, read + 1, depth);
            const auto b = read_sample(row, read + 2, depth);
            write_sample(output, write + 1, target_depth, g * scale);
            write_sample(output, write + 2, target_depth, b * scale);
            matches = matches && image.transparent_color->green == u16(g) &&
                      image.transparent_color->blue == u16(b);
        }
        if (transparent)
            write_sample(
                output, write + channels, target_depth, matches ? 0 : sample_max(target_depth));
    }
}

auto to_pixels(const Image& image, usize max_output_bytes, SharedAllocator output_memory)
    -> PngResult<licolor::PixelBuffer> {
    auto geometry = make_layout(image.header, usize(~rstd::size_t(0)));
    if (geometry.is_err()) return Err(geometry.unwrap_err());
    auto layout = geometry.unwrap();
    auto valid  = validate_sample_layout(image, layout);
    if (valid.is_err()) return Err(valid.unwrap_err());
    auto indices = validate_indices(image, layout);
    if (indices.is_err()) return Err(indices.unwrap_err());

    auto pixels = licolor::PixelBuffer::make(image.header.width,
                                             image.header.height,
                                             expanded_format(image),
                                             max_output_bytes,
                                             rstd::move(output_memory));
    if (pixels.is_err()) return Err(pixel_buffer_error(pixels.unwrap_err()));
    auto output = pixels.unwrap();
    {
        const auto input = image.pixels.as_slice();
        auto       dest  = output.view_mut();
        for (usize y {}; y < usize(image.header.height.to_primitive()); ++y) {
            const auto source = input.subslice(y * layout.row_bytes, layout.row_bytes);
            expand_row(image,
                       source,
                       image.header.width.to_primitive(),
                       dest.bytes.subslice(y * dest.stride, dest.stride));
        }
    }
    return Ok(rstd::move(output));
}
} // namespace lipng
