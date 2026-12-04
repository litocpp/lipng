module lipng:wire;
import :types;
import licrypto;

using namespace rstd::prelude;

namespace lipng
{
inline constexpr array<u8, 8>   png_signature { u8(137), u8('P'), u8('N'), u8('G'),
                                                u8(13),  u8(10),  u8(26),  u8(10) };
inline constexpr rstd::uint32_t png_max_chunk_length = 0x7fffffff;

struct ChunkFrame {
    array<u8, 8> prefix;
    array<u8, 4> checksum;
};

auto frame_chunk(rstd::uint32_t kind, slice<u8> payload) noexcept -> ChunkFrame {
    const auto length = u32(payload.len().to_primitive()).to_be_bytes();
    const auto type   = u32(kind).to_be_bytes();
    auto       crc    = licrypto::Crc32Ieee::make();
    crc.update(type.as_slice());
    crc.update(payload);
    return { { length[usize(0)],
               length[usize(1)],
               length[usize(2)],
               length[usize(3)],
               type[usize(0)],
               type[usize(1)],
               type[usize(2)],
               type[usize(3)] },
             crc.value().to_be_bytes() };
}

auto header_payload(const Header& header) noexcept -> array<u8, 13> {
    const auto width  = header.width.to_be_bytes();
    const auto height = header.height.to_be_bytes();
    return { width[usize(0)],
             width[usize(1)],
             width[usize(2)],
             width[usize(3)],
             height[usize(0)],
             height[usize(1)],
             height[usize(2)],
             height[usize(3)],
             header.bit_depth,
             u8(static_cast<unsigned>(header.color_type)),
             u8(),
             u8(),
             u8(static_cast<unsigned>(header.interlace)) };
}
} // namespace lipng
