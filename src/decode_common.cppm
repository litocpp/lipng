module lipng:decode_common;
import :types;
import :scanlines;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lipng
{
struct ChunkHeader {
    rstd::uint32_t kind;
    usize          size;
};

struct ChunkOrder {
    bool           transparency = false;
    bool           saw_data     = false;
    bool           ended_data   = false;
    rstd::uint32_t ancillary    = 0;
};

inline constexpr auto xmp_prefix = "XML:com.adobe.xmp\0\0\0\0\0"_bytes;
auto collect_chunk(const limediameta::Metadata& metadata, rstd::uint32_t kind, slice<u8> body)
    -> PngResult<empty>;
auto chunk_header(slice<u8> prefix, usize offset) -> PngResult<ChunkHeader>;
auto chunk_name(rstd::uint32_t kind) noexcept -> array<u8, 4>;
auto read_header(Image& image, ChunkHeader chunk, slice<u8> payload, DecodeLimits limits)
    -> PngResult<Layout>;
// The payload is needed for PLTE, tRNS, acTL, and sRGB.
auto accept_chunk(Image& image, ChunkOrder& order, ChunkHeader chunk, slice<u8> payload = {})
    -> PngResult<Option<ChunkLocation>>;
auto validate_row_indices(const Image& image, slice<u8> row, rstd::size_t width)
    -> PngResult<empty>;
auto validate_indices(const Image& image, const Layout& layout) -> PngResult<empty>;
auto expanded_format(const Image& image) noexcept -> licolor::PixelFormat;
void expand_row(const Image& image, slice<u8> row, rstd::size_t width, mut_ref<u8[]> output);
} // namespace lipng
