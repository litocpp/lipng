module lipng;
import :chunks;
import :idat_encoder;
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
    IdatEncoder                   idat;
    EncodeOptions                 options;
    Layout                        layout;
    u32                           height;
    u32                           rows {};
    Vec<u8>                       previous, filtered, trial;
    usize                         written {};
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

    auto push(slice<u8> input, licompto::EncodeAction action) -> PngResult<empty> {
        auto result = idat.push(input, action, [this](slice<u8> payload) {
            return chunk(tag("IDAT"), payload);
        });
        if (result.is_ok() || failed) return result;
        failed = true;
        return Err(rstd::move(result.unwrap_err()).at(written));
    }
};

RowEncoder::RowEncoder(Box<RowEncoderState> state) noexcept: state_(Some(rstd::move(state))) {
}

RowEncoder::RowEncoder(RowEncoder&& other) noexcept: state_(other.state_.take()) {
}

auto RowEncoder::operator=(RowEncoder&& other) noexcept -> RowEncoder& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}

RowEncoder::~RowEncoder() = default;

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

    auto idat = IdatEncoder::make(options, compressed_size, compressed_size);
    if (idat.is_err()) return Err(idat.unwrap_err());
    auto owned = Box<RowEncoderState>::try_make(
        RowEncoderState { sink, idat.unwrap(), options, layout, height });
    if (owned.is_err()) return Err(Error::Allocation());
    auto state = owned.unwrap();
    if (! size_buffer(state->filtered, layout.row_bytes + usize(1)) ||
        (options.filter != Filter::None && ! size_buffer(state->previous, layout.row_bytes)) ||
        (options.filter == Filter::Adaptive && ! size_buffer(state->trial, layout.row_bytes)))
        return Err(Error::Allocation());
    auto start = state->send(png_signature.as_slice());
    if (start.is_err()) return Err(start.unwrap_err());
    const auto ihdr    = header_payload(header);
    auto       initial = state->chunk(tag("IHDR"), ihdr.as_slice());
    if (initial.is_err()) return Err(initial.unwrap_err());
    return Ok(RowEncoder(rstd::move(state)));
}

auto RowEncoder::write_row(slice<u8> row) -> PngResult<empty> {
    if (state_.is_none() || (*state_)->failed || (*state_)->finished ||
        (*state_)->rows == (*state_)->height)
        return Err(Error::InvalidState());
    if (row.len() != (*state_)->layout.row_bytes) return Err(Error::InvalidData());
    {
        auto       output  = (*state_)->filtered.deref_mut();
        auto       payload = output.subslice(usize(1), (*state_)->layout.row_bytes);
        const auto last = (*state_)->rows == u32() ? slice<u8> {} : (*state_)->previous.as_slice();
        auto       filter      = (*state_)->options.filter;
        const auto pixel_bytes = usize(((*state_)->layout.bits_per_pixel + 7) / 8);
        if (filter == Filter::Adaptive)
            filter = filter_adaptive(row, last, payload, (*state_)->trial.deref_mut(), pixel_bytes);
        else
            filter_row(filter, row, last, payload, pixel_bytes);
        output[usize()] = u8(static_cast<unsigned>(filter));
    }
    auto written =
        (*state_)->push((*state_)->filtered.as_slice(), licompto::EncodeAction::Continue);
    if (written.is_err()) return written;
    if (! (*state_)->previous.is_empty())
        rstd::slice_::copy_from_slice((*state_)->previous.deref_mut(), row);
    ++(*state_)->rows;
    return Ok(empty {});
}

auto RowEncoder::finish() -> PngResult<empty> {
    if (state_.is_none() || (*state_)->failed || (*state_)->rows != (*state_)->height)
        return Err(Error::InvalidState());
    if ((*state_)->finished) return Ok(empty {});
    auto compressed = (*state_)->push({}, licompto::EncodeAction::Finish);
    if (compressed.is_err()) return compressed;
    auto ended = (*state_)->chunk(tag("IEND"), {});
    if (ended.is_err()) return ended;
    auto flushed = (*state_)->sink->flush();
    if (flushed.is_err()) {
        (*state_)->failed = true;
        return Err(Error::Io(flushed.unwrap_err()).at((*state_)->written));
    }
    (*state_)->finished = true;
    return Ok(empty {});
}
} // namespace lipng
