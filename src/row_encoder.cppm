export module lipng:row_encoder;
export import :types;

using namespace rstd::prelude;

namespace lipng
{
struct RowEncoderState;
}

export namespace lipng
{
class RowEncoder {
    RowEncoderState* state_;
    explicit RowEncoder(RowEncoderState* state) noexcept: state_(state) {}

public:
    RowEncoder(RowEncoder&&) noexcept;
    auto operator=(RowEncoder&&) noexcept -> RowEncoder&;
    ~RowEncoder();

    // The sink must outlive the encoder. Finish completes the PNG and flushes the sink.
    static auto open(mut_ref<dyn<rstd::io::Write>> sink,
                     u32                           width,
                     u32                           height,
                     licolor::PixelFormat          format,
                     EncodeOptions                 options = {},
                     usize max_working_bytes = usize(256 * 1024 * 1024)) -> PngResult<RowEncoder>;

    auto write_row(slice<u8> row) -> PngResult<empty>;
    auto finish() -> PngResult<empty>;
};
} // namespace lipng
