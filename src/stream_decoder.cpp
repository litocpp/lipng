module lipng;
import :chunks;
import :decode_common;
import :decoder;
import :scanlines;
import :stream_decoder;
import :wire;
import licrypto;

using namespace rstd::prelude;

namespace lipng
{
namespace
{
auto prefix(slice<u8> bytes, usize length) noexcept -> slice<u8> {
    return bytes.subslice(usize(), length);
}

auto remaining(mut_ref<u8[]> bytes, usize size) noexcept -> mut_ref<u8[]> {
    return bytes.subslice(size, bytes.len() - size);
}
} // namespace

struct StreamDecoderState {
    Option<Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>> input;
    slice<u8>                                                      available_input;
    const DecodeLimits                                             limits;
    usize                                                          working_left;
    SharedAllocator                                                working;
    Image                                                          image;
    Layout                                                         layout {};
    ChunkHeader                                                    chunk {};
    ChunkOrder                                                     order;
    usize                                                          position {};
    usize                                                          chunk_offset {};
    usize                                                          chunk_count {};
    usize                                                          chunk_left {};
    licrypto::Crc32Ieee           crc = licrypto::Crc32Ieee::make();
    Option<licompto::ZlibDecoder> zlib;
    array<u8, 8192>               compressed;
    usize                         input_begin {};
    usize                         input_end {};
    usize                         pass_index {};
    usize                         pass_row {};
    PngBuffer<u8>                 row;
    PngBuffer<u8>                 previous;
    bool                          zlib_done = false;
    bool                          complete  = false;
    bool                          failed    = false;

    StreamDecoderState(Option<Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>> reader,
                       DecodeLimits                                                   restrictions,
                       usize                                                          working_bytes,
                       SharedAllocator                                                working)
        : input(rstd::move(reader)),
          limits(restrictions),
          working_left(working_bytes),
          working(rstd::move(working)),
          image { .pixels        = PngBuffer<u8>(this->working.clone()),
                  .palette       = PngBuffer<Rgb8>(this->working.clone()),
                  .palette_alpha = PngBuffer<u8>(this->working.clone()),
                  .ancillary     = PngBuffer<Chunk>(this->working.clone()) },
          row(this->working.clone()),
          previous(this->working.clone()) {}

    auto read_some(mut_ref<u8[]> output) -> PngResult<usize> {
        for (;;) {
            auto read = (*input)->read(output);
            if (read.is_err()) {
                auto error = read.unwrap_err();
                if (error.kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::Interrupted })
                    continue;
                return Err(Error::Io(rstd::move(error)).at(position));
            }
            auto size = read.unwrap();
            if (size > output.len()) return Err(Error::InvalidData().at(position));
            if (size > limits.max_input_bytes - position)
                return Err(Error::LimitExceeded().at(position));
            position += size;
            return Ok(size);
        }
    }

    auto read_exact(mut_ref<u8[]> output) -> PngResult<empty> {
        if (output.len() > limits.max_input_bytes - position)
            return Err(Error::LimitExceeded().at(position));
        if (! input) {
            if (output.len() > available_input.len() - position)
                return Err(Error::UnexpectedEof().at(position));
            rstd::slice_::copy_from_slice(output, available_input.subslice(position, output.len()));
            position += output.len();
            return Ok(empty {});
        }
        while (! output.is_empty()) {
            auto read = read_some(output);
            if (read.is_err()) return Err(read.unwrap_err());
            auto count = read.unwrap();
            if (count == usize()) return Err(Error::UnexpectedEof().at(position));
            output = remaining(output, count);
        }
        return Ok(empty {});
    }

    auto charge(usize size) -> PngResult<empty> {
        if (size > working_left) return Err(Error::LimitExceeded().at(chunk_offset));
        working_left -= size;
        return Ok(empty {});
    }

    auto allocate(PngBuffer<u8>& buffer, usize size) -> PngResult<empty> {
        auto charged = charge(size);
        if (charged.is_err()) return charged;
        if (buffer.try_reserve_exact(size).is_err())
            return Err(Error::Allocation().at(chunk_offset));
        buffer.resize(size, u8());
        return Ok(empty {});
    }

    auto begin_chunk() -> PngResult<empty> {
        if (chunk_count == limits.max_chunks) return Err(Error::LimitExceeded().at(position));
        chunk_offset = position;
        array<u8, 8> bytes;
        auto         read = read_exact(bytes.as_mut_slice());
        if (read.is_err()) return read;
        auto parsed = chunk_header(bytes.as_slice(), chunk_offset);
        if (parsed.is_err()) return Err(parsed.unwrap_err());
        chunk          = parsed.unwrap();
        auto available = limits.max_input_bytes - position;
        if (available < usize(4) || chunk.size > available - usize(4))
            return Err(Error::LimitExceeded().at(chunk_offset));
        chunk_left = chunk.size;
        crc        = licrypto::Crc32Ieee::make();
        crc.update(bytes.as_slice().subslice(usize(4), usize(4)));
        ++chunk_count;
        return Ok(empty {});
    }

    auto payload(mut_ref<u8[]> output) -> PngResult<empty> {
        auto read = read_exact(output);
        if (read.is_err()) return read;
        auto size = output.len();
        crc.update(output.as_ref());
        chunk_left -= size;
        return Ok(empty {});
    }

    auto check_crc() -> PngResult<empty> {
        array<u8, 4> bytes;
        auto         read = read_exact(bytes.as_mut_slice());
        if (read.is_err()) return read;
        if (crc.value() != u32(read_u32(bytes.as_slice(), usize())))
            return Err(Error::ChecksumMismatch().at(chunk_offset));
        return Ok(empty {});
    }

    auto drain_chunk() -> PngResult<empty> {
        while (chunk_left != usize()) {
            auto size = rstd::min(chunk_left, compressed.as_slice().len());
            auto read = payload(compressed.as_mut_slice().subslice(usize(), size));
            if (read.is_err()) return read;
        }
        return check_crc();
    }

    auto accept(slice<u8> body = {}) -> PngResult<Option<ChunkLocation>> {
        auto accepted = accept_chunk(image, order, chunk, body);
        if (accepted.is_err()) return Err(rstd::move(accepted.unwrap_err()).at(chunk_offset));
        return accepted;
    }

    auto retain_chunk(ChunkLocation location, slice<u8> prefetched = {}) -> PngResult<empty> {
        auto charged = charge(usize(sizeof(Chunk)));
        if (charged.is_err()) return charged;
        Chunk metadata { chunk_name(chunk.kind), PngBuffer<u8>(working.clone()), location };
        auto  reserved = allocate(metadata.data, chunk.size);
        if (reserved.is_err()) return reserved;
        if (prefetched.is_empty()) {
            auto read = payload(metadata.data.deref_mut());
            if (read.is_err()) return read;
            auto checked = check_crc();
            if (checked.is_err()) return checked;
        } else {
            rstd::slice_::copy_from_slice(metadata.data.deref_mut(), prefetched);
        }
        auto collected = collect_chunk(limits.metadata, chunk.kind, metadata.data.as_slice());
        if (collected.is_err()) return Err(rstd::move(collected.unwrap_err()).at(chunk_offset));
        if (image.ancillary.try_reserve(usize(1)).is_err())
            return Err(Error::Allocation().at(chunk_offset));
        image.ancillary.push(rstd::move(metadata));
        return Ok(empty {});
    }

    auto read_metadata(bool retain) -> PngResult<empty> {
        if (chunk.kind == tag("sRGB")) {
            if (chunk.size != usize(1)) return Err(Error::InvalidData().at(chunk_offset));
            array<u8, 1> intent;
            auto         read = payload(intent.as_mut_slice());
            if (read.is_err()) return read;
            auto checked = check_crc();
            if (checked.is_err()) return checked;
            auto accepted = accept(intent.as_slice());
            if (accepted.is_err()) return Err(accepted.unwrap_err());
            return retain ? retain_chunk(accepted.unwrap().unwrap(), intent.as_slice())
                          : Ok(empty {});
        }
        if (chunk.kind == tag("PLTE") || chunk.kind == tag("tRNS") || chunk.kind == tag("acTL")) {
            auto capacity = chunk.kind == tag("PLTE")   ? usize(768)
                            : chunk.kind == tag("tRNS") ? usize(256)
                                                        : usize(8);
            if (chunk.size > capacity) return Err(Error::InvalidData().at(chunk_offset));
            auto read = payload(compressed.as_mut_slice().subslice(usize(), chunk.size));
            if (read.is_err()) return read;
            auto checked = check_crc();
            if (checked.is_err()) return checked;
            auto charged = charge(chunk.size);
            if (charged.is_err()) return charged;
            auto accepted = accept(prefix(compressed.as_slice(), chunk.size));
            if (accepted.is_err()) return Err(accepted.unwrap_err());
            return Ok(empty {});
        }
        auto accepted = accept();
        if (accepted.is_err()) return Err(accepted.unwrap_err());
        auto location = accepted.unwrap();
        if (! retain && chunk.kind == tag("iTXt") &&
            limits.metadata.wants(limediameta::PacketKind::Xmp) && chunk.size >= xmp_prefix.len()) {
            auto header = compressed.as_mut_slice().subslice(usize(), xmp_prefix.len());
            auto got    = payload(header);
            if (got.is_err()) return got;
            if (header.as_ref() != xmp_prefix) return drain_chunk();
            auto made = limits.metadata.allocate(chunk_left);
            if (made.is_err())
                return Err((made.unwrap_err() == limediameta::Error::Allocation
                                ? Error::Allocation()
                                : Error::LimitExceeded())
                               .at(chunk_offset));
            auto data = made.unwrap();
            got       = payload(data.deref_mut());
            if (got.is_err()) return got;
            auto checked = check_crc();
            if (checked.is_err()) return checked;
            if (limits.metadata.store(limediameta::PacketKind::Xmp, rstd::move(data)).is_err())
                return Err(Error::LimitExceeded().at(chunk_offset));
            return Ok(empty {});
        }
        if (! retain || location.is_none()) return drain_chunk();
        return retain_chunk(location.unwrap());
    }

    auto read_ihdr() -> PngResult<empty> {
        array<u8, 8> signature;
        auto         read = read_exact(signature.as_mut_slice());
        if (read.is_err()) return read;
        if (! matches_signature(signature.as_slice())) return Err(Error::InvalidData());
        auto begun = begin_chunk();
        if (begun.is_err()) return begun;
        if (chunk.kind != tag("IHDR") || chunk.size != usize(13))
            return Err(Error::InvalidData().at(chunk_offset));
        array<u8, 13> ihdr;
        read = payload(ihdr.as_mut_slice());
        if (read.is_err()) return read;
        auto checked = check_crc();
        if (checked.is_err()) return checked;
        auto parsed = read_header(image, chunk, ihdr.as_slice(), limits);
        if (parsed.is_err()) return Err(rstd::move(parsed.unwrap_err()).at(chunk_offset));
        layout = parsed.unwrap();
        return Ok(empty {});
    }

    auto open() -> PngResult<empty> {
        auto header = read_ihdr();
        if (header.is_err()) return header;
        for (;;) {
            auto begun = begin_chunk();
            if (begun.is_err()) return begun;
            if (chunk.kind == tag("IDAT")) {
                auto accepted = accept();
                if (accepted.is_err()) return Err(accepted.unwrap_err());
                break;
            }
            auto loaded = read_metadata(true);
            if (loaded.is_err()) return loaded;
            if (image.header.animated && ! limits.inspect_animation)
                return Err(Error::UnsupportedAnimation().at(chunk_offset));
        }

        return start_inflater();
    }

    auto start_inflater() -> PngResult<empty> {
        if (image.header.animated) return Ok(empty {});
        if (limits.account_fixed_working_bytes) {
            auto charged = charge(licompto::ZlibDecoder::workspace_bytes());
            if (charged.is_err()) return charged;
        }
        auto made = licompto::ZlibDecoder::make({ { u64(layout.inflated_bytes.to_primitive()) } },
                                                working.clone());
        if (made.is_err()) return Err(Error::Codec(made.unwrap_err()).at(chunk_offset));
        zlib = Some(made.unwrap());
        return Ok(empty {});
    }

    auto next_input() -> PngResult<bool> {
        if (input_begin != input_end) return Ok(true);
        input_begin = input_end = usize();
        while (chunk.kind == tag("IDAT")) {
            if (chunk_left != usize()) {
                auto size = rstd::min(chunk_left, compressed.as_slice().len());
                auto read = payload(compressed.as_mut_slice().subslice(usize(), size));
                if (read.is_err()) return Err(read.unwrap_err());
                input_end = size;
                return Ok(true);
            }
            auto checked = check_crc();
            if (checked.is_err()) return Err(checked.unwrap_err());
            auto begun = begin_chunk();
            if (begun.is_err()) return Err(begun.unwrap_err());
            if (chunk.kind == tag("IDAT")) {
                auto accepted = accept();
                if (accepted.is_err()) return Err(accepted.unwrap_err());
            }
        }
        return Ok(false);
    }

    auto inflate_some(mut_ref<u8[]> output) -> PngResult<usize> {
        while (! zlib_done) {
            auto available = next_input();
            if (available.is_err()) return Err(available.unwrap_err());
            auto bytes = compressed.as_slice().subslice(input_begin, input_end - input_begin);
            auto step  = zlib->process(bytes,
                                       output,
                                       available.unwrap() ? licompto::InputEnd::More
                                                          : licompto::InputEnd::End);
            if (step.is_err()) return Err(Error::Codec(step.unwrap_err()).at(chunk_offset));
            auto progress = step.unwrap();
            input_begin += progress.consumed;
            zlib_done = progress.status == licompto::StreamStatus::StreamEnd;
            if (zlib_done || progress.written != usize()) return Ok(progress.written);
            if (progress.consumed == usize()) return Err(Error::InvalidData().at(chunk_offset));
        }
        return Ok(usize());
    }

    auto inflate_exact(mut_ref<u8[]> output) -> PngResult<empty> {
        while (! output.is_empty()) {
            auto written = inflate_some(output);
            if (written.is_err()) return Err(written.unwrap_err());
            auto size = written.unwrap();
            if (size == usize()) return Err(Error::InvalidData().at(chunk_offset));
            output = remaining(output, size);
        }
        return Ok(empty {});
    }

    auto finish_container(bool retain) -> PngResult<empty> {
        array<u8, 1> probe;
        auto         extra = inflate_some(probe.as_mut_slice());
        if (extra.is_err()) return Err(extra.unwrap_err());
        if (extra.unwrap() != usize() || ! zlib_done)
            return Err(Error::InvalidData().at(chunk_offset));

        // As in the slice decoder, trailing bytes are tolerated in the final IDAT only.
        while (chunk.kind == tag("IDAT")) {
            auto unused = input_begin != input_end || chunk_left != usize();
            input_begin = input_end = usize();
            auto drained            = drain_chunk();
            if (drained.is_err()) return drained;
            auto begun = begin_chunk();
            if (begun.is_err()) return begun;
            if (chunk.kind == tag("IDAT")) {
                if (unused) return Err(Error::InvalidData().at(chunk_offset));
                auto accepted = accept();
                if (accepted.is_err()) return Err(accepted.unwrap_err());
            }
        }

        for (;;) {
            auto loaded = read_metadata(retain);
            if (loaded.is_err()) return loaded;
            if (chunk.kind == tag("IEND")) break;
            auto begun = begin_chunk();
            if (begun.is_err()) return begun;
        }
        if (limits.require_eof) {
            auto end = read_some(probe.as_mut_slice());
            if (end.is_err()) return Err(end.unwrap_err());
            if (end.unwrap() != usize()) return Err(Error::InvalidData().at(chunk_offset));
        }
        complete = true;
        return Ok(empty {});
    }

    auto next_row() -> Option<PassRow> {
        const auto& header = image.header;
        const auto  scans  = passes(header.interlace);
        while (pass_index < scans.len()) {
            const auto& pass    = scans[pass_index];
            const auto  columns = pass_extent(header.width.to_primitive(), pass.x, pass.dx);
            const auto  rows    = pass_extent(header.height.to_primitive(), pass.y, pass.dy);
            if (columns && pass_row < usize(rows)) {
                const auto y = pass.y + pass_row.to_primitive() * pass.dy;
                ++pass_row;
                return Some(PassRow { u32(pass.x), u32(y), u32(pass.dx), u32(columns) });
            }
            ++pass_index;
            pass_row = usize();
        }
        return None();
    }

    auto prepare_rows() -> PngResult<empty> {
        if (row.is_empty()) {
            auto allocated = allocate(row, layout.row_bytes + usize(1));
            if (allocated.is_err()) return allocated;
            allocated = allocate(previous, layout.row_bytes);
            if (allocated.is_err()) return allocated;
        }
        return Ok(empty {});
    }

    auto row_length(const PassRow& span) const -> usize {
        return usize(row_bytes_for(span.count.to_primitive(), layout.bits_per_pixel));
    }

    auto read_row(const PassRow& span, mut_ref<u8[]> output) -> PngResult<empty> {
        auto prepared = prepare_rows();
        if (prepared.is_err()) return prepared;
        auto read = inflate_exact(row.deref_mut().subslice(usize(), row_length(span) + usize(1)));
        if (read.is_err()) return read;
        return expand(span, output);
    }

    auto expand(const PassRow& span, mut_ref<u8[]> output) -> PngResult<empty> {
        const auto columns     = span.count.to_primitive();
        const auto length      = row_length(span);
        const auto byte_filter = row[usize()].get().to_primitive();
        auto       pixels      = row.deref_mut().subslice(usize(1), length);
        const auto last = pass_row == usize(1) ? slice<u8> {} : prefix(previous.as_slice(), length);
        auto       unfiltered = unfilter_row(static_cast<Filter>(byte_filter),
                                             pixels.as_ref(),
                                             pixels,
                                             last,
                                             usize((layout.bits_per_pixel + 7) / 8));
        if (unfiltered.is_err()) return Err(rstd::move(unfiltered.unwrap_err()).at(chunk_offset));
        const auto samples = pixels.as_ref();
        auto       valid   = validate_row_indices(image, samples, columns);
        if (valid.is_err()) return Err(rstd::move(valid.unwrap_err()).at(chunk_offset));
        if (! output.is_empty()) {
            const auto size = usize(columns) * licolor::pixel_bytes(expanded_format(image));
            expand_row(image, samples, columns, output.subslice(usize(), size));
        }
        rstd::slice_::copy_from_slice(previous.deref_mut().subslice(usize(), length), samples);
        return Ok(empty {});
    }

    auto decode_all() -> PngResult<empty> {
        auto unpacked = decode_scanlines(
            image.header,
            layout,
            working,
            [&](PngBuffer<u8>& buffer, usize size) {
                return allocate(buffer, size);
            },
            [&] {
                return working_left;
            },
            [&](mut_ref<u8[]> output) {
                return inflate_exact(output);
            },
            [&](usize released) {
                working_left += released;
                return finish_container(true);
            });
        if (unpacked.is_err()) return Err(unpacked.unwrap_err());
        image.pixels = unpacked.unwrap();
        return validate_indices(image, layout);
    }
};

struct IncrementalDecoderState : StreamDecoderState {
    enum class Phase
    {
        Header,
        Chunk,
        Metadata,
        Data,
        End
    };
    Phase           phase = Phase::Header;
    usize           input_size {};
    bool            input_finished {};
    Option<PassRow> span;
    usize           row_filled {};
    bool            trailing_bytes {};

    IncrementalDecoderState(DecodeLimits    restrictions,
                            usize           working_bytes,
                            SharedAllocator allocator)
        : StreamDecoderState(None(), restrictions, working_bytes, rstd::move(allocator)) {}

    auto available() const -> usize { return available_input.len() - position; }

    auto need_input() const -> PngResult<IncrementalStep> {
        if (input_finished) return Err(Error::UnexpectedEof().at(available_input.len()));
        return Ok(IncrementalStep { IncrementalStep::Status::NeedInput });
    }

    auto start_chunk() -> PngResult<empty> {
        auto begun = begin_chunk();
        if (begun.is_err()) return begun;
        if (chunk.kind != tag("IDAT")) {
            if (order.saw_data && ! zlib_done) return Err(Error::InvalidData().at(chunk_offset));
            phase = Phase::Metadata;
            return Ok(empty {});
        }
        if (trailing_bytes) return Err(Error::InvalidData().at(chunk_offset));
        auto accepted = accept();
        if (accepted.is_err()) return Err(accepted.unwrap_err());
        phase = Phase::Data;
        if (zlib) return Ok(empty {});
        return start_inflater();
    }

    auto inflate_row(mut_ref<u8[]> output) -> PngResult<Option<PassRow>> {
        auto prepared = prepare_rows();
        if (prepared.is_err()) return Err(prepared.unwrap_err());
        const auto size  = span ? row_length(*span) + usize(1) : usize(1);
        const auto bytes = available_input.subslice(position, rstd::min(available(), chunk_left));
        auto       step  = zlib->process(bytes,
                                         row.deref_mut().subslice(row_filled, size - row_filled),
                                         licompto::InputEnd::More);
        if (step.is_err()) return Err(Error::Codec(step.unwrap_err()).at(chunk_offset));
        auto progress = step.unwrap();
        if (! bytes.is_empty() && progress.consumed == usize() && progress.written == usize())
            return Err(Error::InvalidData().at(chunk_offset));
        crc.update(prefix(bytes, progress.consumed));
        position += progress.consumed;
        chunk_left -= progress.consumed;
        zlib_done = progress.status == licompto::StreamStatus::StreamEnd;
        row_filled += progress.written;
        if (row_filled == size) {
            if (! span) return Err(Error::InvalidData().at(chunk_offset));
            auto expanded = expand(*span, output);
            if (expanded.is_err()) return Err(expanded.unwrap_err());
            row_filled = usize();
            auto done  = span.take();
            span       = next_row();
            if (zlib_done && span) return Err(Error::InvalidData().at(chunk_offset));
            return Ok(rstd::move(done));
        }
        if (zlib_done && span) return Err(Error::InvalidData().at(chunk_offset));
        return Ok(Option<PassRow> {});
    }

    auto advance(mut_ref<u8[]> output) -> PngResult<IncrementalStep> {
        using Status = IncrementalStep::Status;
        if (order.saw_data && span) {
            auto size = usize(image.header.width.to_primitive())
                            .checked_mul(licolor::pixel_bytes(expanded_format(image)));
            if (! size) return Err(Error::LimitExceeded());
            if (output.len() != *size) return Err(Error::InvalidData());
        }
        for (;;) {
            switch (phase) {
            case Phase::Header: {
                if (available() < usize(33)) return need_input();
                auto header = read_ihdr();
                if (header.is_err()) return Err(header.unwrap_err());
                phase = Phase::Chunk;
                break;
            }
            case Phase::Chunk: {
                if (available() < usize(8)) return need_input();
                const bool before_data = ! order.saw_data;
                auto       started     = start_chunk();
                if (started.is_err()) return Err(started.unwrap_err());
                if (before_data && phase == Phase::Data) {
                    if (image.header.animated)
                        return Err(Error::UnsupportedAnimation().at(chunk_offset));
                    span = next_row();
                    return Ok(IncrementalStep { Status::Metadata });
                }
                break;
            }
            case Phase::Metadata: {
                if (available() < chunk_left + usize(4)) return need_input();
                auto loaded = read_metadata(! order.saw_data);
                if (loaded.is_err()) return Err(loaded.unwrap_err());
                if (image.header.animated && ! limits.inspect_animation)
                    return Err(Error::UnsupportedAnimation().at(chunk_offset));
                phase = chunk.kind == tag("IEND") ? Phase::End : Phase::Chunk;
                break;
            }
            case Phase::Data: {
                if (! zlib_done) {
                    auto result = inflate_row(output);
                    if (result.is_err()) return Err(result.unwrap_err());
                    if (auto produced = result.unwrap())
                        return Ok(IncrementalStep { Status::Row, *produced });
                    if (! zlib_done && chunk_left != usize()) {
                        if (available() == usize()) return need_input();
                        break;
                    }
                }
                if (available() < chunk_left + usize(4)) return need_input();
                trailing_bytes = chunk_left != usize();
                auto drained   = drain_chunk();
                if (drained.is_err()) return Err(drained.unwrap_err());
                phase = Phase::Chunk;
                break;
            }
            case Phase::End:
                if (limits.require_eof && available() != usize())
                    return Err(Error::InvalidData().at(position));
                if (! input_finished) return need_input();
                complete = true;
                return Ok(IncrementalStep { Status::Complete });
            }
        }
    }
};

IncrementalDecoder::IncrementalDecoder(Storage state) noexcept: state_(Some(rstd::move(state))) {
}
IncrementalDecoder::IncrementalDecoder(IncrementalDecoder&& other) noexcept
    : state_(other.state_.take()) {
}
auto IncrementalDecoder::operator=(IncrementalDecoder&& other) noexcept -> IncrementalDecoder& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}
IncrementalDecoder::~IncrementalDecoder() = default;

auto IncrementalDecoder::make(DecodeLimits limits, usize max_working_bytes, SharedAllocator working)
    -> PngResult<IncrementalDecoder> {
    if (limits.account_fixed_working_bytes) {
        const auto fixed = usize(sizeof(IncrementalDecoderState));
        if (fixed > max_working_bytes) return Err(Error::LimitExceeded());
        max_working_bytes -= fixed;
    }
    auto control = working.clone();
    auto made =
        Storage::try_make_in(rstd::move(control), limits, max_working_bytes, rstd::move(working));
    if (made.is_err()) return Err(Error::Allocation());
    return Ok(IncrementalDecoder(made.unwrap()));
}

auto IncrementalDecoder::advance(slice<u8> prefix, bool final, mut_ref<u8[]> output)
    -> PngResult<IncrementalStep> {
    if (! state_ || (*state_)->failed || (*state_)->complete) return Err(Error::InvalidState());
    auto& state = **state_;
    if (prefix.len() < state.input_size ||
        (state.input_finished && (! final || prefix.len() != state.input_size)))
        return Err(Error::InvalidState());
    if (prefix.len() > state.limits.max_input_bytes) return Err(Error::LimitExceeded());
    state.input_size      = prefix.len();
    state.input_finished  = final;
    state.available_input = prefix;
    auto result           = state.advance(output);
    state.available_input = {};
    if (result.is_err()) state.failed = true;
    return result;
}

auto IncrementalDecoder::info() const& noexcept -> const Header& {
    if (! state_) rstd::panic { "moved-from PNG incremental decoder" };
    return (*state_)->image.header;
}

auto IncrementalDecoder::pixel_format() const noexcept -> licolor::PixelFormat {
    if (! state_) rstd::panic { "moved-from PNG incremental decoder" };
    return expanded_format((*state_)->image);
}

auto IncrementalDecoder::reserve_working_bytes(usize bytes) -> PngResult<empty> {
    if (! state_ || (*state_)->failed || (*state_)->complete || ! (*state_)->row.is_empty())
        return Err(Error::InvalidState());
    return (*state_)->charge(bytes);
}

StreamDecoder::StreamDecoder(Storage state) noexcept: state_(Some(rstd::move(state))) {
}

StreamDecoder::StreamDecoder(StreamDecoder&& other) noexcept: state_(other.state_.take()) {
}

auto StreamDecoder::operator=(StreamDecoder&& other) noexcept -> StreamDecoder& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}

StreamDecoder::~StreamDecoder() = default;

auto StreamDecoder::open(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                         DecodeLimits                                           limits,
                         usize                                                  max_working_bytes,
                         SharedAllocator working) -> PngResult<StreamDecoder> {
    if (limits.account_fixed_working_bytes) {
        auto fixed_bytes = usize(sizeof(StreamDecoderState));
        if (fixed_bytes > max_working_bytes) return Err(Error::LimitExceeded());
        max_working_bytes -= fixed_bytes;
    }
    auto control = working.clone();
    auto made    = Storage::try_make_in(rstd::move(control),
                                        Some(rstd::move(input)),
                                        limits,
                                        max_working_bytes,
                                        rstd::move(working));
    if (made.is_err()) return Err(Error::Allocation());
    auto state  = made.unwrap();
    auto opened = state->open();
    if (opened.is_err()) return Err(opened.unwrap_err());
    return Ok(StreamDecoder(rstd::move(state)));
}

auto StreamDecoder::info() const& noexcept -> const Header& {
    if (state_.is_none()) rstd::panic { "moved-from PNG stream decoder" };
    return (*state_)->image.header;
}

auto StreamDecoder::pixel_format() const noexcept -> licolor::PixelFormat {
    if (state_.is_none()) rstd::panic { "moved-from PNG stream decoder" };
    return expanded_format((*state_)->image);
}

auto StreamDecoder::reserve_working_bytes(usize bytes) -> PngResult<empty> {
    if (state_.is_none() || (*state_)->failed || (*state_)->complete || ! (*state_)->row.is_empty())
        return Err(Error::InvalidState());
    return (*state_)->charge(bytes);
}

auto StreamDecoder::read_row(mut_ref<u8[]> output) -> PngResult<empty> {
    if (state_.is_none() || (*state_)->failed || (*state_)->complete)
        return Err(Error::InvalidState());
    if (info().animated) return Err(Error::UnsupportedAnimation());
    if ((*state_)->image.header.interlace != Interlace::None)
        return Err(Error::UnsupportedInterlace());
    auto read = read_pass_row(output);
    if (read.is_err()) return Err(read.unwrap_err());
    if (read.unwrap().is_none()) return Err(Error::InvalidState());
    return Ok(empty {});
}

auto StreamDecoder::read_pass_row(mut_ref<u8[]> output) -> PngResult<Option<PassRow>> {
    if (state_.is_none() || (*state_)->failed || (*state_)->complete)
        return Err(Error::InvalidState());
    if (info().animated) return Err(Error::UnsupportedAnimation());
    auto length =
        usize(info().width.to_primitive()).checked_mul(licolor::pixel_bytes(pixel_format()));
    if (length.is_none()) return Err(Error::LimitExceeded());
    if (output.len() != length.unwrap()) return Err(Error::InvalidData());
    auto next = (*state_)->next_row();
    if (next) {
        auto read = (*state_)->read_row(*next, output);
        if (read.is_err()) {
            (*state_)->failed = true;
            return Err(read.unwrap_err());
        }
    }
    return Ok(rstd::move(next));
}

auto StreamDecoder::finish() -> PngResult<empty> {
    if (state_.is_none() || (*state_)->failed) return Err(Error::InvalidState());
    if ((*state_)->complete) return Ok(empty {});
    if (info().animated) return Err(Error::UnsupportedAnimation());
    while (auto next = (*state_)->next_row()) {
        auto read = (*state_)->read_row(*next, {});
        if (read.is_err()) {
            (*state_)->failed = true;
            return read;
        }
    }
    auto finished = (*state_)->finish_container(false);
    if (finished.is_err()) (*state_)->failed = true;
    return finished;
}

auto StreamDecoder::decode() && -> PngResult<Image> {
    if (state_.is_none() || (*state_)->failed || (*state_)->complete || ! (*state_)->row.is_empty())
        return Err(Error::InvalidState());
    if (info().animated) return Err(Error::UnsupportedAnimation());
    auto finished = (*state_)->decode_all();
    if (finished.is_err()) {
        (*state_)->failed = true;
        return Err(finished.unwrap_err());
    }
    return Ok(rstd::move((*state_)->image));
}
} // namespace lipng
