#include <png.h>
#include <string.h>
#include <rstd/macro.hpp>

import lipng;
import rstd.bench;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace rstd::bench;

namespace
{
using lipng::Image;
using lipng::ColorType;
using lipng::Interlace;

constexpr lipng::EncodeOptions encode_options { .filter = lipng::Filter::Paeth };

auto png_error_message(const lipng::Error& error) -> String {
    return rstd::format("{}", error);
}

class LibpngReader {
    png_structp png_ = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop   info_ {};
    slice<u8>   input_;
    Image       image_;

    static void read_bytes(png_structp png, png_bytep output, png_size_t count) {
        [[unsafe]] {
            auto& input = static_cast<LibpngReader*>(png_get_io_ptr(png))->input_;
            if (usize(count) > input.len()) png_error(png, "unexpected end of input");
            memcpy(output, input.as_raw_ptr(), count);
            input = input.subslice(usize(count), input.len() - usize(count));
        }
    }

    void read_colors() {
        [[unsafe]] {
            png_colorp palette {};
            int        palette_count {};
            if (png_get_PLTE(png_, info_, &palette, &palette_count)) {
                for (int i = 0; i < palette_count; ++i)
                    image_.palette.push(
                        { u8(palette[i].red), u8(palette[i].green), u8(palette[i].blue) });
            }
            png_bytep     alpha {};
            int           alpha_count {};
            png_color_16p color {};
            if (! png_get_tRNS(png_, info_, &alpha, &alpha_count, &color)) return;
            switch (image_.header.color_type) {
            case ColorType::Indexed:
                image_.palette_alpha.extend_from_bytes(slice<rstd::byte>::from_raw_parts(
                    reinterpret_cast<const rstd::byte*>(alpha), usize(alpha_count)));
                break;
            case ColorType::Grayscale:
                image_.transparent_color =
                    Some(lipng::TransparentColor { u16(color->gray), {}, {} });
                break;
            case ColorType::Rgb:
                image_.transparent_color = Some(lipng::TransparentColor {
                    u16(color->red), u16(color->green), u16(color->blue) });
                break;
            default: break;
            }
        }
    }

public:
    explicit LibpngReader(slice<u8> input): input_(input) {}
    ~LibpngReader() { png_destroy_read_struct(&png_, &info_, nullptr); }

    auto decode() -> Result<Image, String> {
        if (! png_) return Err("cannot allocate libpng reader"_Str);
        // Codec and buffers live in the caller's frame across longjmp.
        [[unsafe]] {
            if (setjmp(png_jmpbuf(png_))) return Err("libpng decode failed"_Str);
            info_ = png_create_info_struct(png_);
            if (! info_) return Err("cannot allocate libpng read info"_Str);
            png_set_read_fn(png_, this, read_bytes);
            png_set_crc_action(png_, PNG_CRC_ERROR_QUIT, PNG_CRC_ERROR_QUIT);
            png_read_info(png_, info_);
            image_.header = { u32(png_get_image_width(png_, info_)),
                              u32(png_get_image_height(png_, info_)),
                              static_cast<ColorType>(png_get_color_type(png_, info_)),
                              u8(png_get_bit_depth(png_, info_)),
                              png_get_interlace_type(png_, info_) == PNG_INTERLACE_ADAM7
                                  ? Interlace::Adam7
                                  : Interlace::None };
            read_colors();
            const int passes = png_set_interlace_handling(png_);
            png_read_update_info(png_, info_);
            const auto height = image_.header.height.to_primitive();
            const auto stride = png_get_rowbytes(png_, info_);
            const auto limit  = lipng::DecodeLimits {}.max_image_bytes.to_primitive();
            if (height == 0 || stride > limit / height) return Err("libpng image too large"_Str);
            image_.pixels.resize(usize(stride * height), u8());
            auto* pixels = reinterpret_cast<png_bytep>(image_.pixels.as_mut_slice().as_raw_ptr());
            for (int pass = 0; pass < passes; ++pass)
                for (png_uint_32 y = 0; y < height; ++y)
                    png_read_row(png_, pixels + y * stride, nullptr);
            png_read_end(png_, info_);
        }
        return Ok(rstd::move(image_));
    }
};

auto decode_with_libpng(slice<u8> input) -> Result<Image, String> {
    return LibpngReader(input).decode();
}

class LibpngWriter {
    png_structp png_ = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop   info_ {};
    Vec<u8>     output_;

    static void write_bytes(png_structp png, png_bytep input, png_size_t count) {
        [[unsafe]] {
            auto& output = static_cast<LibpngWriter*>(png_get_io_ptr(png))->output_;
            if (output.try_reserve(usize(count)).is_err()) png_error(png, "cannot allocate output");
            output.extend_from_bytes(slice<rstd::byte>::from_raw_parts(
                reinterpret_cast<const rstd::byte*>(input), usize(count)));
        }
    }

    void write_colors(const Image& image) {
        [[unsafe]] {
            if (! image.palette.is_empty()) {
                png_color  palette[256];
                const auto count = image.palette.len().to_primitive();
                for (rstd::size_t i = 0; i < count; ++i) {
                    const auto& color = image.palette[usize(i)];
                    palette[i]        = { color.red.to_primitive(),
                                          color.green.to_primitive(),
                                          color.blue.to_primitive() };
                }
                png_set_PLTE(png_, info_, palette, static_cast<int>(count));
            }
            if (! image.palette_alpha.is_empty()) {
                const auto alpha = image.palette_alpha.as_slice();
                png_set_tRNS(png_,
                             info_,
                             reinterpret_cast<png_const_bytep>(alpha.as_raw_ptr()),
                             static_cast<int>(alpha.len().to_primitive()),
                             nullptr);
            }
            if (image.transparent_color.is_some()) {
                const auto&  key = *image.transparent_color;
                png_color_16 color { 0,
                                     key.red.to_primitive(),
                                     key.green.to_primitive(),
                                     key.blue.to_primitive(),
                                     key.red.to_primitive() };
                png_set_tRNS(png_, info_, nullptr, 0, &color);
            }
        }
    }

public:
    ~LibpngWriter() { png_destroy_write_struct(&png_, &info_); }

    auto encode(const Image& image) -> Result<Vec<u8>, String> {
        if (! png_) return Err("cannot allocate libpng writer"_Str);
        [[unsafe]] {
            if (setjmp(png_jmpbuf(png_))) return Err("libpng encode failed"_Str);
            info_ = png_create_info_struct(png_);
            if (! info_) return Err("cannot allocate libpng write info"_Str);
            png_set_write_fn(png_, this, write_bytes, nullptr);
            const auto& header = image.header;
            const auto  height = header.height.to_primitive();
            png_set_IHDR(png_,
                         info_,
                         header.width.to_primitive(),
                         height,
                         header.bit_depth.to_primitive(),
                         static_cast<int>(header.color_type),
                         header.interlace == Interlace::Adam7 ? PNG_INTERLACE_ADAM7
                                                              : PNG_INTERLACE_NONE,
                         PNG_COMPRESSION_TYPE_DEFAULT,
                         PNG_FILTER_TYPE_DEFAULT);
            png_set_filter(png_, PNG_FILTER_TYPE_BASE, PNG_FILTER_PAETH);
            png_set_compression_buffer_size(png_, encode_options.idat_chunk_bytes.to_primitive());
            write_colors(image);
            png_write_info(png_, info_);
            const int   passes = png_set_interlace_handling(png_);
            const auto  bytes  = image.pixels.as_slice();
            const auto  stride = bytes.len().to_primitive() / height;
            const auto* pixels = reinterpret_cast<png_const_bytep>(bytes.as_raw_ptr());
            for (int pass = 0; pass < passes; ++pass)
                for (png_uint_32 y = 0; y < height; ++y) png_write_row(png_, pixels + y * stride);
            png_write_end(png_, info_);
        }
        return Ok(rstd::move(output_));
    }
};

auto same_image(const Image& a, const Image& b) -> bool {
    const auto& left  = a.header;
    const auto& right = b.header;
    if (left.width != right.width || left.height != right.height ||
        left.bit_depth != right.bit_depth || left.color_type != right.color_type ||
        left.interlace != right.interlace || a.palette.as_slice() != b.palette.as_slice() ||
        a.palette_alpha.as_slice() != b.palette_alpha.as_slice() ||
        a.transparent_color.is_some() != b.transparent_color.is_some())
        return false;
    if (a.transparent_color.is_some()) {
        const auto& x = *a.transparent_color;
        const auto& y = *b.transparent_color;
        if (x.red != y.red || x.green != y.green || x.blue != y.blue) return false;
    }
    const auto first  = a.pixels.as_slice();
    const auto second = b.pixels.as_slice();
    if (first.len() != second.len()) return false;
    const auto depth          = left.bit_depth.to_primitive();
    const auto remaining_bits = left.width.to_primitive() % 8 * depth % 8;
    if (depth >= 8 || remaining_bits == 0) return first == second;

    // Unused bits at the end of packed rows can differ after Adam7 reconstruction.
    const auto stride = first.len() / usize(left.height.to_primitive());
    const auto used   = stride - usize(1);
    const auto mask   = u8(256u - (1u << (8 - remaining_bits)));
    for (usize offset {}; offset < first.len(); offset += stride) {
        if (first.subslice(offset, used) != second.subslice(offset, used) ||
            (first[offset + used] & mask) != (second[offset + used] & mask))
            return false;
    }
    return true;
}

auto add_case(Suite&       suite,
              ref<str>     operation,
              ref<str>     implementation,
              const Image& image,
              auto         run,
              auto         observe) -> Result<empty, String> {
    CaseDescriptor descriptor { .id             = rstd::format("{}/{}", operation, implementation),
                                .suite          = "png"_Str,
                                .revision       = "1"_Str,
                                .implementation = String::make(implementation) };
    const auto     raw_bytes = u64(image.pixels.len().to_primitive());
    const auto     pixel_count =
        u64(image.header.width.to_primitive()) * u64(image.header.height.to_primitive());
    return suite.add_function(rstd::move(descriptor), [=](Bench& bench, ref<str> name) {
        RunConfig config { .unit = "image"_Str, .bytes_per_iteration = raw_bytes };
        config.quantities.push({ "pixels"_Str, WorkUnit::Count, pixel_count });
        auto measured = bench.run_fallible(
            name,
            [&]() -> Result<empty, String> {
                const auto output = rstd_try(run());
                rstd::hint::black_box(observe(output));
                return Ok(empty {});
            },
            rstd::move(config));
        return complete_measurement(rstd::move(measured), Ok(empty {}));
    });
}

auto bench_file(Runner& runner, ref<str> name) -> Result<bool, String> {
    const auto path  = rstd::path::PathBuf::from(name);
    const auto input = rstd_try(rstd::fs::read(path.as_path()).map_err([](const auto& error) {
        return rstd::format("{}", error);
    }));
    auto       image = rstd_try(lipng::decode(input.as_slice()).map_err(png_error_message));
    const auto decode_libpng = [&] {
        return decode_with_libpng(input.as_slice());
    };
    if (! same_image(image, rstd_try(decode_libpng())))
        return Err("decoders produced different images"_Str);

    image.ancillary.clear();
    const auto encode_lipng = [&] {
        return lipng::encode(image, encode_options).map_err(png_error_message);
    };
    const auto encode_libpng = [&] {
        LibpngWriter writer;
        return writer.encode(image);
    };
    const auto lipng_output  = rstd_try(encode_lipng());
    const auto libpng_output = rstd_try(encode_libpng());
    if (! same_image(image, rstd_try(decode_with_libpng(lipng_output.as_slice()))))
        return Err("lipng output does not reproduce the source image in libpng"_Str);
    if (! same_image(image,
                     rstd_try(lipng::decode(libpng_output.as_slice()).map_err(png_error_message))))
        return Err("libpng output does not reproduce the source image in lipng"_Str);

    rstd::io::println("{} ({}×{}, {} input bytes, encoded bytes: lipng {}, libpng {})",
                      name,
                      image.header.width,
                      image.header.height,
                      input.len(),
                      lipng_output.len(),
                      libpng_output.len());
    const auto decode_lipng = [&] {
        return lipng::decode(input.as_slice()).map_err(png_error_message);
    };
    const auto pixels = [](const Image& output) {
        return output.pixels.as_slice();
    };
    const auto bytes = [](const Vec<u8>& output) {
        return output.as_slice();
    };
    Suite suite;
    rstd_try(add_case(suite, "decode"_str, "lipng"_str, image, decode_lipng, pixels));
    rstd_try(add_case(suite, "decode"_str, "libpng"_str, image, decode_libpng, pixels));
    rstd_try(add_case(suite, "encode"_str, "lipng"_str, image, encode_lipng, bytes));
    rstd_try(add_case(suite, "encode"_str, "libpng"_str, image, encode_libpng, bytes));

    ConsoleRenderer renderer;
    for (usize i {}; i < suite.len(); ++i) renderer.include(suite.descriptor(i).id.as_str());
    auto            output = rstd::io::stdout();
    ConsoleReporter reporter { output, rstd::move(renderer) };
    return Ok(rstd_try(runner.run(suite, reporter)).passed());
}
} // namespace

auto main(int argc, const char* const* argv) -> int {
    [[unsafe]] { rstd::env::args_init(argc, argv); }
    RunnerOptions options;
    options.sampling.warmup_iterations = u64(1);
    Vec<String> paths;
    auto        args = rstd::env::args();
    args.next();
    while (auto arg = args.next()) {
        if (*arg == "--help"_str) {
            rstd::io::println(
                "Usage: lipng-bench [--case=OPERATION/CODEC] [--iterations=N] PNG...\n"
                "Use decode or encode and lipng or libpng to select a case for perf.\n"
                "Encoding uses Paeth and each codec's default compression.\n"
                "Local inputs can go in benches/data/.");
            return 0;
        }
        if (auto id = arg->as_str().strip_prefix("--case="_str)) {
            options.id = Some(String::make(*id));
        } else if (auto count = arg->as_str().strip_prefix("--iterations="_str)) {
            auto iterations = rstd::from_str<u64>(*count);
            if (iterations.is_err() || *iterations == u64()) {
                rstd::io::eprintln("--iterations requires a positive integer");
                return 2;
            }
            options.sampling.epochs                 = usize(1);
            options.sampling.exact_epoch_iterations = Some(iterations.unwrap());
        } else {
            paths.push(arg.unwrap());
        }
    }
    if (paths.is_empty()) {
        rstd::io::eprintln("Pass at least one PNG file. See --help.");
        return 2;
    }
    Runner runner(rstd::move(options));
    bool   passed = true;
    for (const auto& path : paths) {
        auto result = bench_file(runner, path.as_str());
        if (result.is_err()) {
            rstd::io::eprintln("{}: {}", path, result.unwrap_err());
            passed = false;
        } else {
            passed &= *result;
        }
    }
    return passed ? 0 : 1;
}
