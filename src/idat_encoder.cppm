export module lipng:idat_encoder;
import :types;

using namespace rstd::prelude;

namespace lipng
{
class IdatEncoder {
    licompto::ZlibEncoder codec_;
    Vec<u8>               buffer_;
    usize                 chunk_size_;
    usize                 pending_ {};

    IdatEncoder(licompto::ZlibEncoder codec, Vec<u8> buffer, usize chunk_size)
        : codec_(rstd::move(codec)), buffer_(rstd::move(buffer)), chunk_size_(chunk_size) {}

public:
    static auto make(EncodeOptions options, usize chunk_size, usize initial_size)
        -> PngResult<IdatEncoder> {
        auto codec = licompto::ZlibEncoder::make(
            { .compression      = options.compression,
              .max_output_bytes = u64(options.max_output_bytes.to_primitive()) });
        if (codec.is_err()) return Err(Error::Codec(codec.unwrap_err()));
        Vec<u8> buffer;
        if (buffer.try_reserve_exact(initial_size).is_err()) return Err(Error::Allocation());
        buffer.resize(initial_size, u8());
        return Ok(IdatEncoder(codec.unwrap(), rstd::move(buffer), chunk_size));
    }

    auto push(slice<u8> input, licompto::EncodeAction action, auto&& emit) -> PngResult<empty> {
        for (;;) {
            if (pending_ == buffer_.len()) {
                const auto grow = rstd::min(pending_, chunk_size_ - pending_);
                if (buffer_.try_reserve_exact(grow).is_err()) return Err(Error::Allocation());
                buffer_.resize(pending_ + grow, u8());
            }
            auto output = buffer_.deref_mut().subslice(pending_, buffer_.len() - pending_);
            auto result = codec_.process(input, output, action);
            if (result.is_err()) {
                auto error = result.unwrap_err();
                if (error.is_LimitExceeded()) return Err(Error::LimitExceeded());
                return Err(Error::Codec(rstd::move(error)));
            }
            const auto progress = result.unwrap();
            pending_ += progress.written;
            const auto ended = progress.status == licompto::StreamStatus::StreamEnd;
            if (pending_ != usize() && (pending_ == chunk_size_ || ended)) {
                auto sent = emit(buffer_.as_slice().subslice(usize(), pending_));
                if (sent.is_err()) return sent;
                pending_ = usize();
            }
            if (ended) return Ok(empty {});
            if (progress.consumed != usize())
                input = input.subslice(progress.consumed, input.len() - progress.consumed);
            if (action == licompto::EncodeAction::Continue && input.is_empty() &&
                progress.status != licompto::StreamStatus::NeedOutput)
                return Ok(empty {});
            if (progress.consumed == usize() && progress.written == usize())
                return Err(Error::InvalidState());
        }
    }
};
} // namespace lipng
