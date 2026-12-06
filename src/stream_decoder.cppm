export module lipng:stream_decoder;
export import :types;

using namespace rstd::prelude;

namespace lipng
{
struct StreamDecoderState;
}

export namespace lipng
{
class StreamDecoder {
    Option<Box<StreamDecoderState>> state_;
    explicit StreamDecoder(Box<StreamDecoderState> state) noexcept;

public:
    StreamDecoder(const StreamDecoder&)                    = delete;
    auto operator=(const StreamDecoder&) -> StreamDecoder& = delete;
    StreamDecoder(StreamDecoder&& other) noexcept;
    auto operator=(StreamDecoder&& other) noexcept -> StreamDecoder&;
    ~StreamDecoder();

    // Owns one PNG stream, bounded by EOF, and parses through the first IDAT header.
    // The workspace limit covers dynamic pixel buffers and retained chunk data.
    // Enabling account_fixed_working_bytes also covers the stream and inflater state.
    static auto open(Box<dyn<rstd::io::Read>> input,
                     DecodeLimits             limits            = {},
                     usize                    max_working_bytes = usize(256 * 1024 * 1024))
        -> PngResult<StreamDecoder>;
    auto info() const& noexcept [[clang::lifetimebound]] -> const Header&;
    auto info() const&& -> const Header& = delete;
    auto pixel_format() const noexcept -> licolor::PixelFormat;
    // Charges concurrent caller buffers against the working limit before consuming rows.
    auto reserve_working_bytes(usize bytes) -> PngResult<empty>;
    // The destination must hold exactly one expanded row of a non-interlaced PNG.
    auto read_row(mut_ref<u8[]> output) -> PngResult<empty>;
    // Verifies remaining rows, the zlib trailer, PNG chunk checksums, and IEND.
    auto finish() -> PngResult<empty>;
    // Decodes the native image, including Adam7. Call before consuming any rows.
    auto decode() && -> PngResult<Image>;
};
} // namespace lipng
