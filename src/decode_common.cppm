module lipng:decode_common;
import :types;
import :scanlines;

using namespace rstd::prelude;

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
    bool           animated     = false;
    rstd::uint32_t ancillary    = 0;
};

auto chunk_header(slice<u8> prefix, usize offset) -> PngResult<ChunkHeader>;
auto chunk_name(rstd::uint32_t kind) noexcept -> array<u8, 4>;
auto read_header(Image& image, ChunkHeader chunk, slice<u8> payload, DecodeLimits limits)
    -> PngResult<Layout>;
// The payload is only needed for PLTE, tRNS, and acTL. A returned location marks an ancillary chunk.
auto accept_chunk(Image& image, ChunkOrder& order, ChunkHeader chunk, slice<u8> payload = {})
    -> PngResult<Option<ChunkLocation>>;
auto validate_row_indices(const Image& image, slice<u8> row) -> PngResult<empty>;
auto validate_indices(const Image& image, const Layout& layout) -> PngResult<empty>;
auto expanded_format(const Image& image) noexcept -> licolor::PixelFormat;
void expand_row(const Image& image, slice<u8> row, mut_ref<u8[]> output);
} // namespace lipng
