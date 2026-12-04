module lipng:chunks;
import :types;

using namespace rstd::prelude;

namespace lipng
{
using rstd::uint32_t;

constexpr auto tag(const char (&name)[5]) noexcept -> uint32_t {
    [[unsafe]] {
        return (uint32_t(name[0]) << 24) | (uint32_t(name[1]) << 16) | (uint32_t(name[2]) << 8) |
               uint32_t(name[3]);
    }
}

auto read_u32(slice<u8> bytes, usize start) noexcept -> uint32_t {
    uint32_t value = 0;
    for (usize i {}; i < usize(4); ++i) value = (value << 8) | bytes[start + i].to_primitive();
    return value;
}

auto read_u16(slice<u8> bytes, usize start) noexcept -> u16 {
    return u16((unsigned(bytes[start].to_primitive()) << 8) |
               bytes[start + usize(1)].to_primitive());
}

void put_u16(Vec<u8>& bytes, u16 value) {
    bytes.push(u8(value.to_primitive() >> 8));
    bytes.push(u8(value.to_primitive() & 255u));
}

struct ReductionMetadata {
    Option<TransparentColor> background; // Full-range 16-bit components.
    Option<usize>            background_index;
    bool                     valid_background = true;
    bool                     histogram        = false;
};

auto can_rewrite(const Image& image) noexcept -> bool;
auto reduction_metadata(const Image& image) noexcept -> ReductionMetadata;
auto copy_reduction_chunks(const Image&             source,
                           Image&                   output,
                           const ReductionMetadata& metadata,
                           slice<u8>                palette_map = {}) -> PngResult<bool>;
} // namespace lipng
