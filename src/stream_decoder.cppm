export module lipng:stream_decoder;
export import :types;

using namespace rstd::prelude;

namespace lipng
{
struct StreamDecoderState;
struct IncrementalDecoderState;
} // namespace lipng

export namespace lipng
{
struct PassRow {
    u32 x, y, step, count;
};

struct IncrementalStep {
    enum class Status
    {
        NeedInput,
        Metadata,
        Row,
        Complete
    };
    Status  status;
    PassRow row {};
};

class IncrementalDecoder {
    using Storage = Box<IncrementalDecoderState, SharedAllocator>;
    Option<Storage> state_;
    explicit IncrementalDecoder(Storage state) noexcept;

public:
    IncrementalDecoder(const IncrementalDecoder&)                    = delete;
    auto operator=(const IncrementalDecoder&) -> IncrementalDecoder& = delete;
    IncrementalDecoder(IncrementalDecoder&& other) noexcept;
    auto operator=(IncrementalDecoder&& other) noexcept -> IncrementalDecoder&;
    ~IncrementalDecoder();

    static auto make(DecodeLimits    limits            = {},
                     usize           max_working_bytes = usize(256 * 1024 * 1024),
                     SharedAllocator working           = {}) -> PngResult<IncrementalDecoder>;
    // Supply a growing prefix of one PNG. No input or output pointer survives this call.
    // After Metadata, pass a full expanded row as for StreamDecoder::read_pass_row.
    auto advance(slice<u8> prefix, bool final, mut_ref<u8[]> output = {})
        -> PngResult<IncrementalStep>;
    auto info() const& noexcept [[clang::lifetimebound]] -> const Header&;
    auto info() const&& -> const Header& = delete;
    auto pixel_format() const noexcept -> licolor::PixelFormat;
    auto reserve_working_bytes(usize bytes) -> PngResult<empty>;
};

class StreamDecoder {
    using Storage = Box<StreamDecoderState, SharedAllocator>;
    Option<Storage> state_;
    explicit StreamDecoder(Storage state) noexcept;

public:
    template<typename Reader>
        requires rstd::Impled<Reader, rstd::io::Read>
    static auto open(Reader                       input,
                     DecodeLimits                 limits            = {},
                     usize                        max_working_bytes = usize(256 * 1024 * 1024),
                     rstd::alloc::SharedAllocator working = {}) -> PngResult<StreamDecoder> {
        using ReadBox = Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>;
        auto owned    = ReadBox::try_make_in(working.clone(), rstd::move(input));
        if (owned.is_err()) return Err(Error::Allocation());
        return open(owned.unwrap(), limits, max_working_bytes, rstd::move(working));
    }

    StreamDecoder(const StreamDecoder&)                    = delete;
    auto operator=(const StreamDecoder&) -> StreamDecoder& = delete;
    StreamDecoder(StreamDecoder&& other) noexcept;
    auto operator=(StreamDecoder&& other) noexcept -> StreamDecoder&;
    ~StreamDecoder();

    // Owns one PNG stream and parses through the first IDAT header.
    // The workspace limit covers dynamic pixel buffers and retained chunk data.
    // Enabling account_fixed_working_bytes also covers the stream and inflater state.
    static auto open(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                     DecodeLimits                                           limits = {},
                     usize           max_working_bytes = usize(256 * 1024 * 1024),
                     SharedAllocator working           = {}) -> PngResult<StreamDecoder>;
    auto        info() const& noexcept [[clang::lifetimebound]] -> const Header&;
    auto        info() const&& -> const Header& = delete;
    auto        pixel_format() const noexcept -> licolor::PixelFormat;
    // Charges concurrent caller buffers against the working limit before consuming rows.
    auto reserve_working_bytes(usize bytes) -> PngResult<empty>;
    // The destination must hold exactly one expanded row of a non-interlaced PNG.
    auto read_row(mut_ref<u8[]> output) -> PngResult<empty>;
    // Supply a full expanded row. The first count pixels belong at (x + i * step, y).
    // None marks the end of the scanlines. Call finish() to validate the trailer.
    auto read_pass_row(mut_ref<u8[]> output) -> PngResult<Option<PassRow>>;
    // Verifies remaining rows, the zlib trailer, PNG chunk checksums, and IEND.
    auto finish() -> PngResult<empty>;
    // Decodes the native image, including Adam7. Call before consuming any rows.
    auto decode() && -> PngResult<Image>;
};
} // namespace lipng
