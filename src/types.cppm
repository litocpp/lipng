module;
#include <rstd/enum.hpp>
export module lipng:types;
export import rstd;
export import licompto;
export import licolor;
export import limediameta;

using namespace rstd::prelude;

export namespace lipng
{
class Error {
    RSTD_ENUM(Error,
              (InvalidData),
              (UnexpectedEof),
              (ChecksumMismatch),
              (UnsupportedChunk),
              (UnsupportedAnimation),
              (InvalidState),
              (LimitExceeded),
              (Allocation),
              (Codec, (licompto::Error cause;)),
              (Io, (rstd::io::Error cause;)),
              (UnsupportedInterlace))

private:
    usize offset_ {};

public:
    constexpr auto offset() const noexcept -> usize { return offset_; }
    constexpr auto at(usize offset) && noexcept -> Error {
        offset_ = offset;
        return rstd::move(*this);
    }
};

template<typename T>
using PngResult = Result<T, Error>;

enum class ColorType : unsigned
{
    Grayscale      = 0,
    Rgb            = 2,
    Indexed        = 3,
    GrayscaleAlpha = 4,
    Rgba           = 6
};

enum class Interlace : unsigned
{
    None  = 0,
    Adam7 = 1
};

enum class Filter : unsigned
{
    None     = 0,
    Sub      = 1,
    Up       = 2,
    Average  = 3,
    Paeth    = 4,
    Adaptive = 5
};

struct Header {
    u32       width {};
    u32       height {};
    ColorType color_type = ColorType::Rgba;
    u8        bit_depth { 8 };
    Interlace interlace = Interlace::None;
    bool      srgb {};
    bool      has_icc_profile {};
    bool      has_gamma_or_chromaticities {};
    bool      animated {};
};

using licolor::Rgb8;

struct TransparentColor {
    u16 red {}, green {}, blue {};
};

enum class ChunkLocation
{
    BeforePalette,
    BeforeData,
    AfterData
};

using rstd::alloc::SharedAllocator;
template<typename T>
using PngBuffer = ::alloc::vec::Vec<T, SharedAllocator>;

struct Chunk {
    array<u8, 4>  type;
    PngBuffer<u8> data;
    ChunkLocation location = ChunkLocation::BeforeData;
};

struct Image {
    Header header;
    // Top-down packed rows, most-significant bits first, with big-endian 16-bit samples.
    PngBuffer<u8>   pixels;
    PngBuffer<Rgb8> palette;
    // Omitted palette alpha values are opaque.
    PngBuffer<u8> palette_alpha;
    // For grayscale only the first component (red) is used.
    Option<TransparentColor> transparent_color;
    PngBuffer<Chunk>         ancillary;

    auto exif(limediameta::Limits limits = {}) const& [[clang::lifetimebound]]
    -> limediameta::MetaResult<Option<limediameta::Exif>>;
    auto exif(limediameta::Limits = {})
        const&& -> limediameta::MetaResult<Option<limediameta::Exif>> = delete;
    auto set_exif(const limediameta::Exif& exif) -> PngResult<empty>;
};

struct DecodeLimits {
    usize max_input_bytes { 256 * 1024 * 1024 };
    usize max_image_bytes { 256 * 1024 * 1024 };
    usize max_chunks { 65536 };
    bool  inspect_animation {};
    // Includes the fixed stream and inflater allocations in the stream working budget.
    bool account_fixed_working_bytes {};
    // By default a PNG ends at IEND, even when the input contains more data.
    bool                  require_eof {};
    limediameta::Metadata metadata {};
};

struct EncodeOptions {
    Filter                filter      = Filter::Adaptive;
    licompto::Compression compression = licompto::Compression::Default;
    u32                   idat_chunk_bytes { 65536 };
    usize                 max_output_bytes { ~rstd::size_t(0) };
};

enum class InterlacePolicy
{
    Auto, // Try deinterlacing Adam7 input when reductions are enabled.
    Preserve,
    NonInterlaced,
    Adam7
};

struct OptimizeOptions {
    DecodeLimits          limits;
    licompto::Compression compression = licompto::Compression::Best;
    bool                  reduce      = true;
    // Explicit output layouts can require rewriting to a larger file.
    InterlacePolicy interlace = InterlacePolicy::Auto;
};
} // namespace lipng

export namespace rstd
{
template<>
struct Impl<fmt::Display, lipng::Error> : ImplBase<lipng::Error> {
    auto fmt(fmt::Formatter& f) const -> bool {
        using namespace rstd::literals;
        const auto& error = this->self();
        auto        write = [&](ref<str> label) {
            return f.write_fmt(fmt::Arguments::make("PNG error {} at {}", label, error.offset()));
        };
        RSTD_MATCH(error) {
            RSTD_CASE(InvalidData) {
                return write("invalid data"_str);
            }
            RSTD_CASE(UnexpectedEof) {
                return write("unexpected end of input"_str);
            }
            RSTD_CASE(ChecksumMismatch) {
                return write("chunk checksum mismatch"_str);
            }
            RSTD_CASE(UnsupportedChunk) {
                return write("unsupported chunk"_str);
            }
            RSTD_CASE(UnsupportedAnimation) {
                return write("unsupported animation"_str);
            }
            RSTD_CASE(InvalidState) {
                return write("invalid decoder state"_str);
            }
            RSTD_CASE(LimitExceeded) {
                return write("size or chunk limit exceeded"_str);
            }
            RSTD_CASE(Allocation) {
                return write("allocation failed"_str);
            }
            RSTD_CASE(Codec, cause) {
                return write("zlib codec failed"_str) &&
                       f.write_fmt(fmt::Arguments::make(": {}", cause));
            }
            RSTD_CASE(Io, cause) {
                return write("I/O failed"_str) && f.write_fmt(fmt::Arguments::make(": {}", cause));
            }
            RSTD_CASE(UnsupportedInterlace) {
                return write("row access requires a non-interlaced PNG"_str);
            }
        }
        return false;
    }
};
template<>
struct Impl<fmt::Debug, lipng::Error> : Impl<fmt::Display, lipng::Error> {};
template<>
struct Impl<error::Error, lipng::Error> : DefaultInImpl<error::Error, lipng::Error> {
    auto source() const noexcept -> Option<error::ErrorRef> {
        RSTD_MATCH(this->self()) {
            RSTD_CASE(Codec, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
            RSTD_CASE(Io, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
        default: return None();
        }
    }
};
} // namespace rstd
