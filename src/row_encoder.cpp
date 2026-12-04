module lipng;
import :chunks;
import :row_encoder;
import :scanlines;
import :wire;

using namespace rstd::prelude;

namespace lipng
{
namespace
{
auto direct_header(u32 width, u32 height, licolor::PixelFormat format) -> PngResult<Header> {
    using enum licolor::PixelFormat;
    Header header { width, height, ColorType::Grayscale, u8(8), Interlace::None };
    switch (format) {
    case Gray8: header.color_type = ColorType::Grayscale; break;
    case Gray16:
        header.color_type = ColorType::Grayscale;
        header.bit_depth  = u8(16);
        break;
    case GrayAlpha8: header.color_type = ColorType::GrayscaleAlpha; break;
    case GrayAlpha16:
        header.color_type = ColorType::GrayscaleAlpha;
        header.bit_depth  = u8(16);
        break;
    case Rgb8: header.color_type = ColorType::Rgb; break;
    case Rgb16:
        header.color_type = ColorType::Rgb;
        header.bit_depth  = u8(16);
        break;
    case Rgba8: header.color_type = ColorType::Rgba; break;
    case Rgba16:
        header.color_type = ColorType::Rgba;
        header.bit_depth  = u8(16);
        break;
    default: return Err(Error::InvalidData());
    }
    return Ok(header);
}
} // namespace

struct RowEncoderState {
    mut_ref<dyn<rstd::io::Write>> sink;
    licompto::ZlibEncoder         codec;
    EncodeOptions                 options;
    Layout                        layout;
    u32                           height;
    u32                           rows {};
    Vec<u8>                       previous, filtered, trial, compressed;
    usize                         pending {}, written {};
    bool                          failed = false, finished = false;

    auto send(slice<u8> bytes) -> PngResult<empty> {
        auto result = rstd::io::write_all(*sink, bytes);
        if (result.is_err()) {
            failed = true;
            return Err(Error::Io(result.unwrap_err()).at(written));
        }
        written += bytes.len();
        return Ok(empty {});
    }

    auto chunk(rstd::uint32_t kind, slice<u8> bytes) -> PngResult<empty> {
        const auto remaining = options.max_output_bytes - written;
        if (remaining < usize(12) || bytes.len() > remaining - usize(12)) {
            failed = true;
            return Err(Error::LimitExceeded().at(written));
        }
        const auto frame = frame_chunk(kind, bytes);
        auto       head  = send(frame.prefix.as_slice());
        if (head.is_err()) return head;
        auto data = send(bytes);
        if (data.is_err()) return data;
        return send(frame.checksum.as_slice());
    }

    auto emit() -> PngResult<empty> {
        if (pending == usize()) return Ok(empty {});
        auto payload = slice<u8>::from_raw_parts(compressed.as_slice().as_raw_ptr(), pending);
        auto result  = chunk(tag("IDAT"), payload);
        if (result.is_ok()) pending = usize();
        return result;
    }

    auto push(slice<u8> input, licompto::EncodeAction action) -> PngResult<empty> {
        for (;;) {
            auto output = mut_ref<u8[]>::from_raw_parts(compressed.as_mut_slice().as_raw_ptr() +
                                                            pending.to_primitive(),
                                                        compressed.len() - pending);
            auto result = codec.process(input, output, action);
            if (result.is_err()) {
                failed     = true;
                auto error = result.unwrap_err();
                if (error.is_LimitExceeded()) return Err(Error::LimitExceeded().at(written));
                return Err(Error::Codec(rstd::move(error)).at(written));
            }
            const auto progress = result.unwrap();
            pending += progress.written;
            if (pending == compressed.len() ||
                progress.status == licompto::StreamStatus::StreamEnd) {
                auto sent = emit();
                if (sent.is_err()) return sent;
            }
            if (progress.status == licompto::StreamStatus::StreamEnd) return Ok(empty {});
            if (progress.consumed != usize())
                input =
                    slice<u8>::from_raw_parts(input.as_raw_ptr() + progress.consumed.to_primitive(),
                                              input.len() - progress.consumed);
            if (action == licompto::EncodeAction::Continue && input.is_empty() &&
                progress.status != licompto::StreamStatus::NeedOutput)
                return Ok(empty {});
            if (progress.consumed == usize() && progress.written == usize()) {
                failed = true;
                return Err(Error::InvalidState().at(written));
            }
        }
    }
};

namespace
{
void destroy(RowEncoderState* state) noexcept {
    if (state) {
        auto storage =
            Box<RowEncoderState>::from_raw(rstd::mut_ptr<RowEncoderState>::from_raw_parts(state));
    }
}
} // namespace

RowEncoder::RowEncoder(RowEncoder&& other) noexcept: state_(rstd::exchange(other.state_, nullptr)) {
}
auto RowEncoder::operator=(RowEncoder&& other) noexcept -> RowEncoder& {
    if (this != &other) {
        destroy(state_);
        state_ = rstd::exchange(other.state_, nullptr);
    }
    return *this;
}
RowEncoder::~RowEncoder() {
    destroy(state_);
}

auto RowEncoder::open(mut_ref<dyn<rstd::io::Write>> sink,
                      u32                           width,
                      u32                           height,
                      licolor::PixelFormat          format,
                      EncodeOptions                 options,
                      usize                         max_working_bytes) -> PngResult<RowEncoder> {
    if (sink == nullptr || options.idat_chunk_bytes == u32() ||
        options.idat_chunk_bytes > u32(png_max_chunk_length) ||
        static_cast<unsigned>(options.filter) > static_cast<unsigned>(Filter::Adaptive))
        return Err(Error::InvalidData());
    auto parsed = direct_header(width, height, format);
    if (parsed.is_err()) return Err(parsed.unwrap_err());
    const auto header   = parsed.unwrap();
    auto       geometry = make_layout(header, usize::MAX);
    if (geometry.is_err()) return Err(geometry.unwrap_err());
    const auto layout = geometry.unwrap();

    auto rows_total = layout.row_bytes.checked_mul(usize(options.filter == Filter::Adaptive ? 3
                                                         : options.filter == Filter::None   ? 1
                                                                                            : 2));
    if (rows_total.is_none() || rows_total.unwrap() >= max_working_bytes ||
        max_working_bytes - rows_total.unwrap() < usize(2))
        return Err(Error::LimitExceeded());
    auto compressed_size = rstd::min(usize(options.idat_chunk_bytes.to_primitive()), usize(65536));
    compressed_size =
        rstd::min(compressed_size, max_working_bytes - rows_total.unwrap() - usize(1));
    if (options.max_output_bytes < usize(33)) return Err(Error::LimitExceeded());

    auto codec = licompto::ZlibEncoder::make(
        { .compression      = options.compression,
          .max_output_bytes = u64(options.max_output_bytes.to_primitive()) });
    if (codec.is_err()) return Err(Error::Codec(codec.unwrap_err()));
    auto owned = Box<RowEncoderState>::try_make(
        RowEncoderState { sink, codec.unwrap(), options, layout, height });
    if (owned.is_err()) return Err(Error::Allocation());
    auto state = owned.unwrap();
    if (! size_buffer(state->filtered, layout.row_bytes + usize(1)) ||
        ! size_buffer(state->compressed, compressed_size) ||
        (options.filter != Filter::None && ! size_buffer(state->previous, layout.row_bytes)) ||
        (options.filter == Filter::Adaptive && ! size_buffer(state->trial, layout.row_bytes)))
        return Err(Error::Allocation());
    auto start = state->send(png_signature.as_slice());
    if (start.is_err()) return Err(start.unwrap_err());
    const auto ihdr    = header_payload(header);
    auto       initial = state->chunk(tag("IHDR"), ihdr.as_slice());
    if (initial.is_err()) return Err(initial.unwrap_err());
    return Ok(RowEncoder(rstd::move(state).into_raw().as_raw_ptr()));
}

auto RowEncoder::write_row(slice<u8> row) -> PngResult<empty> {
    if (! state_ || state_->failed || state_->finished || state_->rows == state_->height)
        return Err(Error::InvalidState());
    if (row.len() != state_->layout.row_bytes) return Err(Error::InvalidData());
    auto        output      = state_->filtered.as_mut_slice();
    const auto* last        = state_->rows == u32() || state_->previous.is_empty()
                                  ? nullptr
                                  : state_->previous.as_slice().as_raw_ptr();
    auto        filter      = state_->options.filter;
    const auto  length      = row.len().to_primitive();
    const auto  pixel_bytes = (state_->layout.bits_per_pixel + 7) / 8;
    if (filter == Filter::Adaptive)
        filter = filter_adaptive(row.as_raw_ptr(),
                                 last,
                                 output.as_raw_ptr() + 1,
                                 state_->trial.as_mut_slice().as_raw_ptr(),
                                 length,
                                 pixel_bytes);
    else
        filter_row(filter, row.as_raw_ptr(), last, output.as_raw_ptr() + 1, length, pixel_bytes);
    output[usize()] = u8(static_cast<unsigned>(filter));
    auto written    = state_->push(state_->filtered.as_slice(), licompto::EncodeAction::Continue);
    if (written.is_err()) return written;
    if (! state_->previous.is_empty())
        rstd::mem::memcpy(
            state_->previous.as_mut_slice().as_raw_ptr(), row.as_raw_ptr(), row.len());
    ++state_->rows;
    return Ok(empty {});
}

auto RowEncoder::finish() -> PngResult<empty> {
    if (! state_ || state_->failed || state_->rows != state_->height)
        return Err(Error::InvalidState());
    if (state_->finished) return Ok(empty {});
    auto compressed = state_->push({}, licompto::EncodeAction::Finish);
    if (compressed.is_err()) return compressed;
    auto ended = state_->chunk(tag("IEND"), {});
    if (ended.is_err()) return ended;
    auto flushed = state_->sink->flush();
    if (flushed.is_err()) {
        state_->failed = true;
        return Err(Error::Io(flushed.unwrap_err()).at(state_->written));
    }
    state_->finished = true;
    return Ok(empty {});
}
} // namespace lipng
