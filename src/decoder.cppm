export module lipng:decoder;
export import :types;
import :scanlines;

using namespace rstd::prelude;

export namespace lipng
{
class Decoder {
    struct DataChunk {
        slice<u8> payload;
        usize     offset;
    };
    Image          image_;
    Vec<DataChunk> data_;
    Layout         layout_ {};
    bool           consumed_ = false;

    Decoder() = default;

public:
    // Validates the chunk envelope and borrows the image data until decoding completes.
    static auto open(slice<u8> input, DecodeLimits limits = {}) -> PngResult<Decoder>;
    auto        info() const noexcept -> const Header& { return image_.header; }
    auto        is_animated() const noexcept -> bool { return image_.header.animated; }
    auto        decode() && -> PngResult<Image>;
};

auto matches_signature(slice<u8> input) noexcept -> bool;
auto decode(slice<u8> input, DecodeLimits limits = {}) -> PngResult<Image>;
auto encode(const Image& image, EncodeOptions options = {}) -> PngResult<Vec<u8>>;
auto optimize(slice<u8> input, OptimizeOptions options = {}) -> PngResult<Vec<u8>>;
// Expands stored samples to interleaved pixels, retaining 16-bit precision and straight alpha.
auto to_pixels(const Image&    image,
               usize           max_output_bytes = usize(256 * 1024 * 1024),
               SharedAllocator output           = {}) -> PngResult<licolor::PixelBuffer>;
} // namespace lipng
