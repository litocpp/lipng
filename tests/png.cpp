#include <rstd/test/gtest.hpp>
import lipng;
import licrypto;
import rstd.test;

using namespace rstd::prelude;
using namespace rstd::literals;
using lipng::ChunkLocation;
using lipng::ColorType;
using lipng::Filter;
using lipng::Interlace;

namespace
{
struct Format {
    ColorType color;
    unsigned  depth;
    unsigned  channels;
};

constexpr Format formats[] = {
    { ColorType::Grayscale, 1, 1 },
    { ColorType::Grayscale, 2, 1 },
    { ColorType::Grayscale, 4, 1 },
    { ColorType::Grayscale, 8, 1 },
    { ColorType::Grayscale, 16, 1 },
    { ColorType::Rgb, 8, 3 },
    { ColorType::Rgb, 16, 3 },
    { ColorType::Indexed, 1, 1 },
    { ColorType::Indexed, 2, 1 },
    { ColorType::Indexed, 4, 1 },
    { ColorType::Indexed, 8, 1 },
    { ColorType::GrayscaleAlpha, 8, 2 },
    { ColorType::GrayscaleAlpha, 16, 2 },
    { ColorType::Rgba, 8, 4 },
    { ColorType::Rgba, 16, 4 },
};

constexpr Filter filters[] = {
    Filter::None, Filter::Sub, Filter::Up, Filter::Average, Filter::Paeth, Filter::Adaptive,
};

auto sample_byte(unsigned value) -> u8 {
    return u8(static_cast<rstd::uint8_t>(value));
}

auto test_pixels(Format format, unsigned width, unsigned height, Interlace interlace)
    -> lipng::Image {
    lipng::Image image;
    image.header = { u32(width), u32(height), format.color, sample_byte(format.depth), interlace };
    auto row_bytes = (width * format.channels * format.depth + 7) / 8;
    image.pixels.resize(usize(row_bytes * height), u8(0));
    if (format.color == ColorType::Indexed) {
        image.palette.push({ u8(19), u8(28), u8(37) });
        image.palette.push({ u8(46), u8(55), u8(64) });
        image.palette_alpha.push(u8(17));
    }
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            auto sample = x * 13 + y * 17 + 2 * (x ^ y);
            auto row    = y * row_bytes;
            if (format.depth < 8) {
                auto bits   = x * format.depth;
                auto shift  = 8 - format.depth - bits % 8;
                auto mask   = format.color == ColorType::Indexed ? 1u : (1u << format.depth) - 1;
                auto offset = usize(row + bits / 8);
                image.pixels[offset] = image.pixels[offset] | sample_byte((sample & mask) << shift);
            } else if (format.color == ColorType::Indexed) {
                image.pixels[usize(row + x)] = sample_byte(sample & 1);
            } else {
                auto pixel_bytes = format.channels * (format.depth / 8);
                for (unsigned b = 0; b < pixel_bytes; ++b)
                    image.pixels[usize(row + x * pixel_bytes + b)] = sample_byte(sample + b * 31);
            }
        }
    }
    return image;
}

auto bytes(slice<u8> data) -> Vec<u8> {
    Vec<u8> copy;
    copy.extend_from_slice(data);
    return copy;
}

auto image_bytes(slice<u8> data) -> lipng::PngBuffer<u8> {
    lipng::PngBuffer<u8> copy;
    copy.extend_from_slice(data);
    return copy;
}

auto chunk_type(slice<u8> name) -> array<u8, 4> {
    return { name[usize(0)], name[usize(1)], name[usize(2)], name[usize(3)] };
}

void append_chunk(Vec<u8>& png, slice<u8> name, slice<u8> data) {
    auto length = u32(data.len().to_primitive()).to_be_bytes();
    png.extend_from_slice(length.as_slice());
    png.extend_from_slice(name);
    png.extend_from_slice(data);
    licrypto::Crc32Ieee crc;
    crc.update(name);
    crc.update(data);
    auto checksum = crc.value().to_be_bytes();
    png.extend_from_slice(checksum.as_slice());
}

auto one_pixel_png() -> Vec<u8> {
    auto png = bytes("\x89PNG\r\n\x1a\n"_bytes);
    append_chunk(png, "IHDR"_bytes, "\x00\x00\x00\x01\x00\x00\x00\x01\x08\x00\x00\x00\x00"_bytes);
    return png;
}

constexpr auto gray_zlib = "\x78\x9c\x63\xa8\x02\x00\x00\x7c\x00\x7b"_bytes;
constexpr auto zero_zlib = "\x78\x9c\x63\x60\x00\x00\x00\x02\x00\x01"_bytes;

void expect_roundtrip(const lipng::Image& image, Filter filter) {
    auto encoded = lipng::encode(image, { filter });
    ASSERT_TRUE(encoded.is_ok());
    auto png     = encoded.unwrap();
    auto decoded = lipng::decode(png.as_slice());
    ASSERT_TRUE(decoded.is_ok());
    const auto& output = decoded.unwrap();
    EXPECT_EQ(output.header.width, image.header.width);
    EXPECT_EQ(output.header.height, image.header.height);
    EXPECT_EQ(output.header.bit_depth, image.header.bit_depth);
    EXPECT_TRUE(output.header.color_type == image.header.color_type);
    EXPECT_TRUE(output.header.interlace == image.header.interlace);
    EXPECT_EQ(output.pixels.as_slice(), image.pixels.as_slice());
    EXPECT_EQ(output.palette.len(), image.palette.len());
    EXPECT_EQ(output.palette_alpha.as_slice(), image.palette_alpha.as_slice());
    if (image.header.color_type == ColorType::Indexed && output.palette.len() == usize(2)) {
        EXPECT_EQ(output.palette[usize(0)].red, u8(19));
        EXPECT_EQ(output.palette[usize(1)].blue, u8(64));
    }
}

auto random_byte(rstd::uint32_t& state) -> u8 {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return sample_byte(state);
}
} // namespace

TEST(Png, LegalColorsDepthsFiltersAndAdam7) {
    for (const auto& format : formats) {
        auto ordinary = test_pixels(format, 13, 9, Interlace::None);
        auto adam7    = test_pixels(format, 13, 9, Interlace::Adam7);
        auto single   = test_pixels(format, 1, 1, Interlace::Adam7);
        for (auto filter : filters) {
            expect_roundtrip(ordinary, filter);
            expect_roundtrip(adam7, filter);
            expect_roundtrip(single, filter);
        }
    }
}

TEST(Png, PackedAdam7KeepsOddWidthRows) {
    for (unsigned depth : { 1u, 2u, 4u }) {
        auto image = test_pixels({ ColorType::Grayscale, depth, 1 }, 515, 11, Interlace::Adam7);
        expect_roundtrip(image, Filter::Paeth);
    }
    auto indexed = test_pixels({ ColorType::Indexed, 4, 1 }, 515, 11, Interlace::Adam7);
    expect_roundtrip(indexed, Filter::Paeth);
}

TEST(Png, PackedPaletteChecksOnlyPresentSamples) {
    for (unsigned depth : { 1u, 2u, 4u, 8u }) {
        const auto width    = 8 / depth + 1;
        const auto padding  = sample_byte((1u << (8 - depth)) - 1);
        const auto make_png = [&](u8 first, u8 tail) {
            auto                png = bytes("\x89PNG\r\n\x1a\n"_bytes);
            const array<u8, 13> header {
                u8(), u8(), u8(),  sample_byte(width), u8(),
                u8(), u8(), u8(1), sample_byte(depth), u8(3),
                u8(), u8(), u8(),
            };
            append_chunk(png, "IHDR"_bytes, header.as_slice());
            append_chunk(png, "PLTE"_bytes, "\x12\x34\x56"_bytes);
            const array<u8, 3> row { u8(), first, tail };
            auto compressed = licompto::compress<licompto::ZlibEncoder>(row.as_slice()).unwrap();
            append_chunk(png, "IDAT"_bytes, compressed.as_slice());
            append_chunk(png, "IEND"_bytes, {});
            return png;
        };
        auto png   = make_png(u8(), padding);
        auto image = lipng::decode(png.as_slice()).unwrap();
        EXPECT_EQ(image.pixels[usize(1)], padding);
        EXPECT_TRUE(lipng::encode(image, { Filter::None }).is_ok());

        const auto invalid     = sample_byte(1u << (8 - depth));
        const auto bad_tail    = padding | invalid;
        image.pixels[usize(1)] = bad_tail;
        auto from_image        = lipng::encode(image, { Filter::None });
        ASSERT_TRUE(from_image.is_err());
        EXPECT_TRUE(from_image.unwrap_err().is_InvalidData());
        for (const auto& bad : { make_png(invalid, padding), make_png(u8(), bad_tail) }) {
            auto whole = lipng::decode(bad.as_slice());
            ASSERT_TRUE(whole.is_err());
            EXPECT_TRUE(whole.unwrap_err().is_InvalidData());
            auto stream = lipng::StreamDecoder::open(rstd::io::Cursor(bad.as_slice())).unwrap();
            array<u8, 27> expanded;
            auto          read =
                stream.read_row(expanded.as_mut_slice().subslice(usize(), usize(width * 3)));
            ASSERT_TRUE(read.is_err());
            EXPECT_TRUE(read.unwrap_err().is_InvalidData());
        }
    }
}

TEST(Png, OpenReusesParsedStateAcrossSplitIdat) {
    auto                 image = test_pixels({ ColorType::Rgba, 16, 4 }, 5, 3, Interlace::Adam7);
    lipng::EncodeOptions options;
    options.idat_chunk_bytes = u32(1);
    auto png                 = lipng::encode(image, options).unwrap();
    auto decoder             = lipng::Decoder::open(png.as_slice()).unwrap();
    EXPECT_EQ(decoder.info().width, u32(5));
    EXPECT_EQ(decoder.info().height, u32(3));
    EXPECT_EQ(decoder.info().bit_depth, u8(16));
    EXPECT_TRUE(decoder.info().interlace == Interlace::Adam7);
    EXPECT_FALSE(decoder.is_animated());
    auto decoded = rstd::move(decoder).decode().unwrap();
    EXPECT_EQ(decoded.pixels.as_slice(), image.pixels.as_slice());
    EXPECT_TRUE(rstd::move(decoder).decode().is_err());
}

TEST(Png, IdatCanEndWithUnusedBytes) {
    auto idat = bytes(gray_zlib);
    idat.push(u8(0x43));
    auto png = one_pixel_png();
    append_chunk(png, "IDAT"_bytes, {});
    append_chunk(png, "IDAT"_bytes, idat.as_slice());
    append_chunk(png, "IEND"_bytes, {});
    EXPECT_EQ(lipng::decode(png.as_slice()).unwrap().pixels[usize(0)], u8('z'));

    auto not_final = one_pixel_png();
    append_chunk(not_final, "IDAT"_bytes, idat.as_slice());
    append_chunk(not_final, "IDAT"_bytes, "x"_bytes);
    append_chunk(not_final, "IEND"_bytes, {});
    EXPECT_TRUE(lipng::decode(not_final.as_slice()).is_err());

    auto interrupted = one_pixel_png();
    append_chunk(interrupted, "IDAT"_bytes, {});
    append_chunk(interrupted, "tEXt"_bytes, "k\0v"_bytes);
    append_chunk(interrupted, "IDAT"_bytes, gray_zlib);
    append_chunk(interrupted, "IEND"_bytes, {});
    EXPECT_TRUE(lipng::decode(interrupted.as_slice()).is_err());
}

TEST(Png, ChunkAndZlibChecksumsAreIndependent) {
    auto png = one_pixel_png();
    append_chunk(png, "IDAT"_bytes, gray_zlib);
    append_chunk(png, "IEND"_bytes, {});
    auto last = png.len() - usize(1);
    png[last] = png[last] ^ u8(1);
    auto crc  = lipng::Decoder::open(png.as_slice());
    ASSERT_TRUE(crc.is_err());
    EXPECT_TRUE(crc.unwrap_err().is_ChecksumMismatch());
    png.pop();
    EXPECT_TRUE(lipng::Decoder::open(png.as_slice()).is_err());

    auto wrong_adler                          = bytes(gray_zlib);
    wrong_adler[wrong_adler.len() - usize(1)] = u8(0);
    auto observable                           = one_pixel_png();
    append_chunk(observable, "IDAT"_bytes, wrong_adler.as_slice());
    append_chunk(observable, "IEND"_bytes, {});
    auto decoder = lipng::Decoder::open(observable.as_slice()).unwrap();
    auto decoded = rstd::move(decoder).decode();
    ASSERT_TRUE(decoded.is_err());
    auto error = decoded.unwrap_err();
    ASSERT_TRUE(error.is_Codec());
    EXPECT_TRUE(error.as_Codec().cause.is_ChecksumMismatch());
}

TEST(Png, ReadAndWriteLimits) {
    auto png = one_pixel_png();
    append_chunk(png, "IDAT"_bytes, gray_zlib);
    append_chunk(png, "IEND"_bytes, {});
    lipng::DecodeLimits limits;
    limits.max_input_bytes = png.len() - usize(1);
    auto input             = lipng::decode(png.as_slice(), limits);
    ASSERT_TRUE(input.is_err());
    EXPECT_TRUE(input.unwrap_err().is_LimitExceeded());
    limits                 = {};
    limits.max_image_bytes = usize(1);
    auto inflated          = lipng::decode(png.as_slice(), limits);
    ASSERT_TRUE(inflated.is_err());
    EXPECT_TRUE(inflated.unwrap_err().is_LimitExceeded());
    limits            = {};
    limits.max_chunks = usize(2);
    auto chunks       = lipng::decode(png.as_slice(), limits);
    ASSERT_TRUE(chunks.is_err());
    EXPECT_TRUE(chunks.unwrap_err().is_LimitExceeded());

    auto                 image   = lipng::decode(png.as_slice()).unwrap();
    auto                 encoded = lipng::encode(image).unwrap();
    lipng::EncodeOptions options;
    options.max_output_bytes = encoded.len() - usize(1);
    auto output              = lipng::encode(image, options);
    ASSERT_TRUE(output.is_err());
    EXPECT_TRUE(output.unwrap_err().is_LimitExceeded());
}

TEST(Png, WholeImagePreservesLargeIdatAndExactDeflateBoundary) {
    const auto image = test_pixels({ ColorType::Grayscale, 8, 1 }, 255, 384, Interlace::None);
    const auto limit = usize(80000);
    lipng::EncodeOptions options { .filter           = Filter::None,
                                   .compression      = licompto::Compression::None,
                                   .idat_chunk_bytes = u32(limit.to_primitive()) };
    const auto           png = lipng::encode(image, options).unwrap();

    Vec<u8> filtered;
    for (usize y {}; y < usize(384); ++y) {
        filtered.push(u8());
        filtered.extend_from_slice(image.pixels.as_slice().subslice(y * usize(255), usize(255)));
    }
    const auto compressed = licompto::compress<licompto::ZlibEncoder>(
                                filtered.as_slice(), { .compression = options.compression })
                                .unwrap();
    const auto data       = png.as_slice();
    const auto first      = usize(33);
    const auto second     = first + limit + usize(12);
    const auto tail       = compressed.len() - limit;
    EXPECT_EQ(data.subslice(first, usize(8)), "\x00\x01\x38\x80IDAT"_bytes);
    EXPECT_EQ(data.subslice(first + usize(8), limit),
              compressed.as_slice().subslice(usize(), limit));
    EXPECT_EQ(data.subslice(second + usize(4), usize(4)), "IDAT"_bytes);
    EXPECT_EQ(data.subslice(second + usize(8), tail), compressed.as_slice().subslice(limit, tail));
    EXPECT_EQ(lipng::decode(data).unwrap().pixels.as_slice(), image.pixels.as_slice());
}

TEST(Png, RowEncoderEmitsWithinWorkingBudget) {
    auto cursor = rstd::io::Cursor(Vec<u8>());
    {
        auto                 sink = dyn<rstd::io::Write>::from_ref(cursor);
        lipng::EncodeOptions options { .filter = Filter::None };
        auto                 rejected = lipng::RowEncoder::open(
            sink, u32(2), u32(1), licolor::PixelFormat::Gray8, options, usize(3));
        ASSERT_TRUE(rejected.is_err());
        EXPECT_TRUE(rejected.unwrap_err().is_LimitExceeded());
        auto encoder = lipng::RowEncoder::open(
                           sink, u32(2), u32(1), licolor::PixelFormat::Gray8, options, usize(4))
                           .unwrap();
        ASSERT_TRUE(encoder.write_row("\x11\x22"_bytes).is_ok());
        ASSERT_TRUE(encoder.finish().is_ok());
        ASSERT_TRUE(encoder.finish().is_ok());
    }
    const auto bytes = cursor.get_ref().as_slice();
    EXPECT_EQ(bytes.subslice(usize(33), usize(8)), "\x00\x00\x00\x01IDAT"_bytes);
    EXPECT_EQ(lipng::decode(bytes).unwrap().pixels.as_slice(), "\x11\x22"_bytes);
}

TEST(Png, TransparencyAndAncillaryPlacement) {
    auto image = test_pixels({ ColorType::Rgb, 16, 3 }, 2, 3, Interlace::None);
    image.transparent_color =
        Some(lipng::TransparentColor { u16(0x1234), u16(0x5678), u16(0x9abc) });
    image.palette.push({ u8(43), u8(54), u8(65) });
    image.ancillary.push({ chunk_type("gAMA"_bytes),
                           image_bytes("\x00\x00\xb1\x8f"_bytes),
                           ChunkLocation::BeforePalette });
    image.ancillary.push(
        { chunk_type("tEXt"_bytes), image_bytes("Name\0before"_bytes), ChunkLocation::BeforeData });
    image.ancillary.push(
        { chunk_type("vpAg"_bytes), image_bytes("after"_bytes), ChunkLocation::AfterData });
    auto png     = lipng::encode(image).unwrap();
    auto decoded = lipng::decode(png.as_slice()).unwrap();
    ASSERT_TRUE(decoded.transparent_color.is_some());
    EXPECT_EQ(decoded.transparent_color->red, u16(0x1234));
    EXPECT_EQ(decoded.transparent_color->green, u16(0x5678));
    EXPECT_EQ(decoded.transparent_color->blue, u16(0x9abc));
    ASSERT_EQ(decoded.palette.len(), usize(1));
    EXPECT_EQ(decoded.palette[usize(0)].green, u8(54));
    ASSERT_EQ(decoded.ancillary.len(), usize(3));
    for (usize i {}; i < decoded.ancillary.len(); ++i) {
        EXPECT_EQ(decoded.ancillary[i].type.as_slice(), image.ancillary[i].type.as_slice());
        EXPECT_EQ(decoded.ancillary[i].data.as_slice(), image.ancillary[i].data.as_slice());
        EXPECT_TRUE(decoded.ancillary[i].location == image.ancillary[i].location);
    }
}

TEST(Png, TransparencyIgnoresBitsAboveSampleDepth) {
    auto png = one_pixel_png();
    append_chunk(png, "tRNS"_bytes, "\xa5\x7a"_bytes);
    append_chunk(png, "IDAT"_bytes, gray_zlib);
    append_chunk(png, "IEND"_bytes, {});
    auto image = lipng::decode(png.as_slice()).unwrap();
    ASSERT_TRUE(image.transparent_color.is_some());
    EXPECT_EQ(image.transparent_color->red, u16(0x7a));
    EXPECT_EQ(image.pixels.as_slice()[usize(0)], u8(0x7a));
}

TEST(Png, OptimizePreservesHiddenRgbAndMetadata) {
    auto image = test_pixels({ ColorType::Rgba, 8, 4 }, 17, 11, Interlace::None);
    for (usize i { 3 }; i < image.pixels.len(); i += usize(4)) image.pixels[i] = u8(0);
    image.ancillary.push(
        { chunk_type("tEXt"_bytes), image_bytes("Name\0keep"_bytes), ChunkLocation::AfterData });
    auto original  = lipng::encode(image, { Filter::None, licompto::Compression::None }).unwrap();
    auto optimized = lipng::optimize(original.as_slice()).unwrap();
    EXPECT_LT(optimized.len(), original.len());
    auto decoded = lipng::decode(optimized.as_slice()).unwrap();
    EXPECT_TRUE(decoded.header.color_type == ColorType::Rgba);
    EXPECT_EQ(decoded.pixels.as_slice(), image.pixels.as_slice());
    ASSERT_EQ(decoded.ancillary.len(), usize(1));
    EXPECT_EQ(decoded.ancillary[usize(0)].data.as_slice(), "Name\0keep"_bytes);
    EXPECT_TRUE(decoded.ancillary[usize(0)].location == ChunkLocation::AfterData);
}

TEST(Png, OptimizeOnlyReducesExactRepresentations) {
    auto           rgba = test_pixels({ ColorType::Rgba, 8, 4 }, 47, 31, Interlace::None);
    Vec<u8>        expected_rgb;
    rstd::uint32_t state = 0x4f535812;
    for (usize i {}; i < rgba.pixels.len(); i += usize(4)) {
        for (usize c {}; c < usize(3); ++c) {
            auto channel       = random_byte(state);
            rgba.pixels[i + c] = channel;
            expected_rgb.push(u8(channel));
        }
        rgba.pixels[i + usize(3)] = u8(255);
    }
    auto opaque_png = lipng::encode(rgba, { Filter::None, licompto::Compression::None }).unwrap();
    auto opaque_optimized = lipng::optimize(opaque_png.as_slice()).unwrap();
    auto opaque           = lipng::decode(opaque_optimized.as_slice()).unwrap();
    EXPECT_TRUE(opaque.header.color_type == ColorType::Rgb);
    EXPECT_EQ(opaque.pixels.as_slice(), expected_rgb.as_slice());

    auto    exact = test_pixels({ ColorType::Grayscale, 16, 1 }, 47, 31, Interlace::Adam7);
    Vec<u8> expected_gray;
    for (usize i {}; i < exact.pixels.len(); i += usize(2)) {
        auto channel               = random_byte(state);
        exact.pixels[i]            = channel;
        exact.pixels[i + usize(1)] = channel;
        expected_gray.push(u8(channel));
    }
    exact.transparent_color = Some(lipng::TransparentColor { u16(0x2d2d), u16(0), u16(0) });
    auto exact_png = lipng::encode(exact, { Filter::None, licompto::Compression::None }).unwrap();
    auto exact_optimized = lipng::optimize(exact_png.as_slice()).unwrap();
    auto reduced         = lipng::decode(exact_optimized.as_slice()).unwrap();
    EXPECT_EQ(reduced.header.bit_depth, u8(8));
    EXPECT_EQ(reduced.pixels.as_slice(), expected_gray.as_slice());
    ASSERT_TRUE(reduced.transparent_color.is_some());
    EXPECT_EQ(reduced.transparent_color->red, u16(0x2d));

    exact.pixels[usize(0)]   = exact.pixels[usize(1)] ^ u8(1);
    auto non_exact           = lipng::encode(exact).unwrap();
    auto optimized_non_exact = lipng::optimize(non_exact.as_slice()).unwrap();
    auto preserved           = lipng::decode(optimized_non_exact.as_slice()).unwrap();
    EXPECT_EQ(preserved.header.bit_depth, u8(16));
    EXPECT_EQ(preserved.pixels.as_slice(), exact.pixels.as_slice());
}

TEST(Png, OptimizeReducesIndexedDepthWithoutReorderingPalette) {
    auto           indexed = test_pixels({ ColorType::Indexed, 8, 1 }, 79, 37, Interlace::Adam7);
    rstd::uint32_t state   = 0x2c9351d7;
    for (usize i {}; i < indexed.pixels.len(); ++i) indexed.pixels[i] = random_byte(state) & u8(1);
    auto png       = lipng::encode(indexed, { Filter::None, licompto::Compression::None }).unwrap();
    auto optimized = lipng::optimize(png.as_slice()).unwrap();
    auto decoded   = lipng::decode(optimized.as_slice()).unwrap();
    EXPECT_LT(optimized.len(), png.len());
    ASSERT_EQ(decoded.header.bit_depth, u8(1));
    ASSERT_EQ(decoded.palette.len(), usize(2));
    EXPECT_EQ(decoded.palette[usize(0)].red, u8(19));
    EXPECT_EQ(decoded.palette[usize(1)].blue, u8(64));
    EXPECT_EQ(decoded.palette_alpha.as_slice(), indexed.palette_alpha.as_slice());
    for (unsigned y = 0; y < 37; ++y) {
        for (unsigned x = 0; x < 79; ++x) {
            auto packed = decoded.pixels.as_slice()[usize(y * 10 + x / 8)].to_primitive();
            EXPECT_EQ(sample_byte((packed >> (7 - x % 8)) & 1),
                      indexed.pixels.as_slice()[usize(y * 79 + x)]);
        }
    }
}

TEST(Png, OptimizerReturnsOriginalForNoSavingsUnsafeChunksAndApng) {
    auto minimal = one_pixel_png();
    append_chunk(minimal, "IDAT"_bytes, zero_zlib);
    append_chunk(minimal, "IEND"_bytes, {});
    auto unchanged = lipng::optimize(minimal.as_slice()).unwrap();
    EXPECT_EQ(unchanged.as_slice(), minimal.as_slice());

    auto unsafe = one_pixel_png();
    append_chunk(unsafe, "vpAG"_bytes, "dependent"_bytes);
    append_chunk(unsafe, "IDAT"_bytes, gray_zlib);
    append_chunk(unsafe, "IEND"_bytes, {});
    auto original = lipng::optimize(unsafe.as_slice()).unwrap();
    EXPECT_EQ(original.as_slice(), unsafe.as_slice());
    auto unsafe_image = lipng::decode(unsafe.as_slice()).unwrap();
    auto rejected     = lipng::encode(unsafe_image);
    ASSERT_TRUE(rejected.is_err());
    EXPECT_TRUE(rejected.unwrap_err().is_UnsupportedChunk());
    auto interlace =
        lipng::optimize(unsafe.as_slice(), { .interlace = lipng::InterlacePolicy::Adam7 });
    ASSERT_TRUE(interlace.is_err());
    EXPECT_TRUE(interlace.unwrap_err().is_UnsupportedChunk());

    auto animated = one_pixel_png();
    append_chunk(animated, "acTL"_bytes, "\x00\x00\x00\x01\x00\x00\x00\x00"_bytes);
    append_chunk(animated,
                 "fcTL"_bytes,
                 "\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x00\x01\x00\x00\x00\x00"
                 "\x00\x00\x00\x00\x00\x01\x00\x0a\x00\x00"_bytes);
    append_chunk(animated, "IDAT"_bytes, gray_zlib);
    append_chunk(animated, "IEND"_bytes, {});
    auto decoder = lipng::Decoder::open(animated.as_slice()).unwrap();
    EXPECT_TRUE(decoder.is_animated());
    auto decoded = rstd::move(decoder).decode();
    ASSERT_TRUE(decoded.is_err());
    EXPECT_TRUE(decoded.unwrap_err().is_UnsupportedAnimation());
    auto preserved = lipng::optimize(animated.as_slice()).unwrap();
    EXPECT_EQ(preserved.as_slice(), animated.as_slice());
}

TEST(Png, RecognizesAnimationOnlyWithAnimationControl) {
    auto input = one_pixel_png();
    append_chunk(input, "fcTL"_bytes, {});
    append_chunk(input, "IDAT"_bytes, gray_zlib);
    append_chunk(input, "IEND"_bytes, {});
    auto decoder = lipng::Decoder::open(input.as_slice()).unwrap();
    EXPECT_FALSE(decoder.is_animated());
    EXPECT_TRUE(rstd::move(decoder).decode().is_ok());
    auto optimized = lipng::optimize(input.as_slice()).unwrap();
    EXPECT_EQ(optimized.as_slice(), input.as_slice());
}

namespace
{
using lipng::InterlacePolicy;

void put_sample16(lipng::PngBuffer<u8>& pixels, usize index, unsigned value) {
    pixels[index]            = sample_byte(value >> 8);
    pixels[index + usize(1)] = sample_byte(value);
}

auto optimized_image(const lipng::Image& image, lipng::OptimizeOptions options = {})
    -> lipng::Image {
    auto input  = lipng::encode(image, { Filter::None, licompto::Compression::None }).unwrap();
    auto result = lipng::optimize(input.as_slice(), options).unwrap();
    return lipng::decode(result.as_slice()).unwrap();
}

auto rgba16(const lipng::Image& image, unsigned x, unsigned y) -> u64 {
    auto width    = image.header.width.to_primitive();
    auto depth    = unsigned(image.header.bit_depth.to_primitive());
    auto type     = image.header.color_type;
    auto gray     = type == ColorType::Grayscale || type == ColorType::GrayscaleAlpha;
    auto alpha    = type == ColorType::Rgba || type == ColorType::GrayscaleAlpha;
    auto indexed  = type == ColorType::Indexed;
    auto channels = (gray || indexed ? 1u : 3u) + unsigned(alpha);
    auto bytes    = image.pixels.as_slice();
    auto row      = y * ((width * depth * channels + 7) / 8);
    auto sample   = [&](unsigned channel) -> unsigned {
        auto bit   = (x * channels + channel) * depth;
        auto i     = usize(row + bit / 8);
        auto first = unsigned(bytes[i].to_primitive());
        if (depth == 16) return (first << 8) | bytes[i + usize(1)].to_primitive();
        return (first >> (8 - depth - bit % 8)) & ((1u << depth) - 1);
    };
    auto pack = [](unsigned r, unsigned g, unsigned b, unsigned a) {
        return u64((rstd::uint64_t(r) << 48) | (rstd::uint64_t(g) << 32) |
                   (rstd::uint64_t(b) << 16) | a);
    };
    auto r = sample(0);
    if (indexed) {
        const auto& color = image.palette[usize(r)];
        auto a = usize(r) < image.palette_alpha.len() ? image.palette_alpha[usize(r)] : u8(255);
        return pack(color.red.to_primitive() * 257u,
                    color.green.to_primitive() * 257u,
                    color.blue.to_primitive() * 257u,
                    a.to_primitive() * 257u);
    }
    auto g     = gray ? r : sample(1);
    auto b     = gray ? r : sample(2);
    auto limit = (1u << depth) - 1;
    auto a     = alpha ? sample(channels - 1) : limit;
    if (image.transparent_color.is_some()) {
        const auto& key = *image.transparent_color;
        if (key.red == u16(r) && (gray || (key.green == u16(g) && key.blue == u16(b)))) a = 0;
    }
    auto scale = 65535u / limit;
    return pack(r * scale, g * scale, b * scale, a * scale);
}

void expect_samples(const lipng::Image& before, const lipng::Image& after) {
    ASSERT_EQ(before.header.width, after.header.width);
    ASSERT_EQ(before.header.height, after.header.height);
    for (unsigned y = 0; y < before.header.height.to_primitive(); ++y)
        for (unsigned x = 0; x < before.header.width.to_primitive(); ++x)
            ASSERT_EQ(rgba16(before, x, y), rgba16(after, x, y));
}

auto stored_png(const lipng::Image& image) -> Vec<u8> {
    return lipng::encode(image, { Filter::None, licompto::Compression::None }).unwrap();
}
} // namespace

TEST(Png, ConvertsEqualRgbChannelsToGrayscaleWithMetadata) {
    auto rgb = test_pixels({ ColorType::Rgb, 16, 3 }, 33, 24, Interlace::None);
    for (usize i {}; i < rgb.pixels.len(); i += usize(6)) {
        auto value = (0x1234u + unsigned(i.to_primitive()) * 107u) & 65535u;
        for (usize c {}; c < usize(6); c += usize(2)) put_sample16(rgb.pixels, i + c, value);
    }
    rgb.transparent_color = Some(lipng::TransparentColor { u16(0x1234), u16(0x1234), u16(0x1234) });
    rgb.ancillary.push({ chunk_type("sBIT"_bytes),
                         image_bytes("\x10\x10\x10"_bytes),
                         ChunkLocation::BeforePalette });
    rgb.ancillary.push({ chunk_type("bKGD"_bytes),
                         image_bytes("\x12\x34\x12\x34\x12\x34"_bytes),
                         ChunkLocation::BeforePalette });
    auto gray = optimized_image(rgb);
    EXPECT_TRUE(gray.header.color_type == ColorType::Grayscale);
    EXPECT_EQ(gray.header.bit_depth, u8(16));
    ASSERT_TRUE(gray.transparent_color.is_some());
    EXPECT_EQ(gray.transparent_color->red, u16(0x1234));
    ASSERT_EQ(gray.ancillary.len(), usize(2));
    EXPECT_EQ(gray.ancillary[usize(0)].data.as_slice(), "\x10"_bytes);
    EXPECT_EQ(gray.ancillary[usize(1)].data.as_slice(), "\x12\x34"_bytes);
    expect_samples(rgb, gray);

    rgb.ancillary.push(
        { chunk_type("sRGB"_bytes), image_bytes("\x00"_bytes), ChunkLocation::BeforePalette });
    auto tagged = optimized_image(rgb);
    EXPECT_TRUE(tagged.header.color_type == ColorType::Rgb);
    expect_samples(rgb, tagged);

    auto rgba = test_pixels({ ColorType::Rgba, 16, 4 }, 33, 24, Interlace::None);
    for (usize i {}; i < rgba.pixels.len(); i += usize(8)) {
        auto value = (0x812eu + unsigned(i.to_primitive()) * 53u) & 65535u;
        for (usize c {}; c < usize(6); c += usize(2)) put_sample16(rgba.pixels, i + c, value);
    }
    auto gray_alpha = optimized_image(rgba);
    EXPECT_TRUE(gray_alpha.header.color_type == ColorType::GrayscaleAlpha);
    expect_samples(rgba, gray_alpha);
    put_sample16(rgba.pixels, usize(2), 0xaf0e);
    auto colored = optimized_image(rgba);
    EXPECT_TRUE(colored.header.color_type == ColorType::Rgba);
    expect_samples(rgba, colored);
}

TEST(Png, IndexesExactTruecolorIncludingAlphaAndTransparentRgb) {
    auto           image = test_pixels({ ColorType::Rgba, 16, 4 }, 71, 55, Interlace::None);
    rstd::uint32_t state = 0x47b2fd08;
    using ColorSamples   = array<unsigned, 4>;
    constexpr array<ColorSamples, 4> colors { ColorSamples { 9u, 17u, 43u, 0u },
                                              ColorSamples { 18u, 33u, 71u, 0u },
                                              ColorSamples { 18u, 33u, 71u, 255u },
                                              ColorSamples { 239u, 37u, 134u, 117u } };
    for (usize i {}; i < image.pixels.len(); i += usize(8)) {
        const auto& color = colors[usize(random_byte(state).to_primitive() & 3u)];
        for (unsigned channel = 0; channel < 4; ++channel)
            put_sample16(image.pixels, i + usize(channel * 2), color[usize(channel)] * 257u);
    }
    // A background color outside the pixel palette must remain expressible.
    image.ancillary.push({ chunk_type("bKGD"_bytes),
                           image_bytes("\x25\x25\x76\x76\xad\xad"_bytes),
                           ChunkLocation::BeforePalette });
    auto indexed = optimized_image(image);
    ASSERT_TRUE(indexed.header.color_type == ColorType::Indexed);
    EXPECT_EQ(indexed.header.bit_depth, u8(4));
    EXPECT_EQ(indexed.palette.len(), usize(5));
    ASSERT_EQ(indexed.ancillary.len(), usize(1));
    auto background = indexed.ancillary[usize(0)].data.as_slice();
    ASSERT_EQ(background.len(), usize(1));
    const auto& color = indexed.palette[usize(background[usize(0)].to_primitive())];
    EXPECT_EQ(color.red, u8(0x25));
    EXPECT_EQ(color.green, u8(0x76));
    EXPECT_EQ(color.blue, u8(0xad));
    expect_samples(image, indexed);

    image.pixels[usize(1)] = image.pixels[usize(0)] ^ u8(1);
    auto exact_only        = optimized_image(image);
    EXPECT_TRUE(exact_only.header.color_type == ColorType::Rgba);
    EXPECT_EQ(exact_only.header.bit_depth, u8(16));
    expect_samples(image, exact_only);
}

TEST(Png, UsesAtMost256ExactPaletteEntries) {
    auto           image = test_pixels({ ColorType::Rgba, 8, 4 }, 251, 83, Interlace::None);
    rstd::uint32_t state = 0xced6e04a;
    for (usize i {}; i < image.pixels.len(); i += usize(4)) {
        auto value                 = unsigned(random_byte(state).to_primitive());
        image.pixels[i]            = u8(value);
        image.pixels[i + usize(1)] = sample_byte(value * 103u + 97u);
        image.pixels[i + usize(2)] = sample_byte(value * 73u + 11u);
        image.pixels[i + usize(3)] = u8(73);
    }
    auto indexed = optimized_image(image);
    EXPECT_TRUE(indexed.header.color_type == ColorType::Indexed);
    EXPECT_EQ(indexed.palette.len(), usize(256));
    expect_samples(image, indexed);
    image.pixels[usize(3)] = u8(74);
    auto unchanged_format  = optimized_image(image);
    EXPECT_TRUE(unchanged_format.header.color_type == ColorType::Rgba);
    expect_samples(image, unchanged_format);
}

TEST(Png, DeduplicatesPaletteAndRetainsReferencedBackground) {
    auto image              = test_pixels({ ColorType::Indexed, 8, 1 }, 73, 31, Interlace::Adam7);
    image.palette[usize(1)] = lipng::Rgb8(image.palette[usize(0)]);
    image.palette.push(lipng::Rgb8(image.palette[usize(0)]));
    image.palette.push({ u8(77), u8(57), u8(11) });
    image.palette.push({ u8(222), u8(45), u8(92) });
    image.palette_alpha[usize(0)] = u8(0);
    image.palette_alpha.push(u8(0));
    rstd::uint32_t state = 0x477fdc3c;
    for (usize i {}; i < image.pixels.len(); ++i)
        image.pixels[i] = u8(random_byte(state).to_primitive() % 3);
    image.ancillary.push(
        { chunk_type("bKGD"_bytes), image_bytes("\x03"_bytes), ChunkLocation::BeforeData });
    auto reduced = optimized_image(image);
    EXPECT_EQ(reduced.palette.len(), usize(3));
    EXPECT_EQ(reduced.header.bit_depth, u8(2));
    ASSERT_EQ(reduced.ancillary.len(), usize(1));
    auto background = reduced.ancillary[usize(0)].data.as_slice()[usize(0)].to_primitive();
    EXPECT_EQ(reduced.palette[usize(background)].red, u8(77));
    expect_samples(image, reduced);
}

TEST(Png, PaletteReorderingRemapsHistogramAndBackground) {
    auto image = test_pixels({ ColorType::Indexed, 8, 1 }, 31, 17, Interlace::None);
    image.palette.clear();
    image.palette_alpha.clear();
    lipng::PngBuffer<u8> histogram;
    for (unsigned i = 0; i < 256; ++i) {
        image.palette.push({ u8(i), sample_byte(i * 73), sample_byte(i * 37) });
        image.palette_alpha.push(u8(i == 255 ? 0 : 255));
        histogram.push(u8(0));
        histogram.push(u8(i));
    }
    rstd::uint32_t state = 0x41a3c77d;
    for (usize i {}; i < image.pixels.len(); ++i) image.pixels[i] = random_byte(state);
    image.ancillary.push(
        { chunk_type("hIST"_bytes), rstd::move(histogram), ChunkLocation::BeforeData });
    image.ancillary.push(
        { chunk_type("bKGD"_bytes), image_bytes("\x15"_bytes), ChunkLocation::BeforeData });
    auto sorted = optimized_image(image);
    ASSERT_EQ(sorted.palette.len(), usize(256));
    EXPECT_EQ(sorted.palette_alpha.as_slice(), "\x00"_bytes);
    EXPECT_EQ(sorted.palette[usize(0)].red, u8(255));
    ASSERT_EQ(sorted.ancillary.len(), usize(2));
    auto frequencies = sorted.ancillary[usize(0)].data.as_slice();
    ASSERT_EQ(frequencies.len(), usize(512));
    for (usize i {}; i < usize(256); ++i)
        EXPECT_EQ(frequencies[i * usize(2) + usize(1)], sorted.palette[i].red);
    auto background = sorted.ancillary[usize(1)].data.as_slice()[usize(0)].to_primitive();
    EXPECT_EQ(sorted.palette[usize(background)].red, u8(0x15));
    expect_samples(image, sorted);
}

TEST(Png, UsesTransparentColorKeyOnlyForExactBinaryTransparency) {
    auto           image         = test_pixels({ ColorType::Rgba, 16, 4 }, 41, 17, Interlace::None);
    rstd::uint32_t state         = 0x72df105a;
    auto           random_sample = [&]() -> unsigned {
        auto high = unsigned(random_byte(state).to_primitive());
        return (high << 8) | random_byte(state).to_primitive();
    };
    auto set_pixel = [&](usize i, unsigned r, unsigned a) {
        put_sample16(image.pixels, i, r);
        put_sample16(image.pixels, i + usize(2), 0x0385);
        put_sample16(image.pixels, i + usize(4), 0xb106);
        put_sample16(image.pixels, i + usize(6), a);
    };
    for (usize i {}; i < image.pixels.len(); i += usize(8)) {
        put_sample16(image.pixels, i, random_sample() | 0x2000u);
        put_sample16(image.pixels, i + usize(2), random_sample());
        put_sample16(image.pixels, i + usize(4), random_sample());
        put_sample16(image.pixels, i + usize(6), 65535);
        if (random_byte(state).to_primitive() % 11 == 0) set_pixel(i, 0x1023, 0);
    }
    set_pixel(usize(0), 0x1023, 0);
    set_pixel(usize(8), 0x1023, 0);
    auto keyed = optimized_image(image);
    EXPECT_TRUE(keyed.header.color_type == ColorType::Rgb);
    EXPECT_EQ(keyed.header.bit_depth, u8(16));
    ASSERT_TRUE(keyed.transparent_color.is_some());
    EXPECT_EQ(keyed.transparent_color->red, u16(0x1023));
    EXPECT_EQ(keyed.transparent_color->green, u16(0x0385));
    expect_samples(image, keyed);

    for (auto scenario : { 0u, 1u, 2u }) {
        set_pixel(usize(8),
                  scenario == 0 ? 0x1024 : 0x1023,
                  scenario == 1   ? 65535
                  : scenario == 2 ? 17
                                  : 0);
        auto kept = optimized_image(image);
        EXPECT_TRUE(kept.header.color_type == ColorType::Rgba);
        expect_samples(image, kept);
    }

    auto gray = test_pixels({ ColorType::GrayscaleAlpha, 16, 2 }, 41, 13, Interlace::None);
    for (usize i {}; i < gray.pixels.len(); i += usize(4)) {
        auto transparent = random_byte(state).to_primitive() % 11 == 0;
        put_sample16(gray.pixels, i, transparent ? 0x1405u : random_sample() | 0x2000u);
        put_sample16(gray.pixels, i + usize(2), transparent ? 0 : 65535);
    }
    put_sample16(gray.pixels, usize(0), 0x1405);
    put_sample16(gray.pixels, usize(2), 0);
    auto gray_key = optimized_image(gray);
    EXPECT_TRUE(gray_key.header.color_type == ColorType::Grayscale);
    ASSERT_TRUE(gray_key.transparent_color.is_some());
    EXPECT_EQ(gray_key.transparent_color->red, u16(0x1405));
    expect_samples(gray, gray_key);
}

TEST(Png, SwitchesStaticInterlaceInBothDirections) {
    auto image          = test_pixels({ ColorType::Indexed, 2, 1 }, 13, 9, Interlace::None);
    auto original       = lipng::encode(image).unwrap();
    auto requested      = lipng::OptimizeOptions {};
    requested.reduce    = false;
    requested.interlace = InterlacePolicy::Adam7;
    auto adam7          = lipng::optimize(original.as_slice(), requested).unwrap();
    auto decoded        = lipng::decode(adam7.as_slice()).unwrap();
    EXPECT_TRUE(decoded.header.interlace == Interlace::Adam7);
    expect_samples(image, decoded);

    requested.interlace = InterlacePolicy::Preserve;
    auto preserved      = lipng::optimize(adam7.as_slice(), requested).unwrap();
    EXPECT_TRUE(lipng::Decoder::open(preserved.as_slice()).unwrap().info().interlace ==
                Interlace::Adam7);

    requested.interlace = InterlacePolicy::NonInterlaced;
    auto ordinary       = lipng::optimize(adam7.as_slice(), requested).unwrap();
    auto linear         = lipng::decode(ordinary.as_slice()).unwrap();
    EXPECT_TRUE(linear.header.interlace == Interlace::None);
    expect_samples(image, linear);

    auto very_narrow      = test_pixels({ ColorType::Indexed, 2, 1 }, 2, 1, Interlace::None);
    auto small            = stored_png(very_narrow);
    requested.interlace   = InterlacePolicy::Adam7;
    requested.compression = licompto::Compression::None;
    auto expanded         = lipng::optimize(small.as_slice(), requested).unwrap();
    EXPECT_GT(expanded.len(), small.len());
    auto expanded_image = lipng::decode(expanded.as_slice()).unwrap();
    EXPECT_TRUE(expanded_image.header.interlace == Interlace::Adam7);
    expect_samples(very_narrow, expanded_image);
    requested.limits.max_image_bytes = usize(2);
    auto limited                     = lipng::optimize(small.as_slice(), requested);
    ASSERT_TRUE(limited.is_err());
    EXPECT_TRUE(limited.unwrap_err().is_LimitExceeded());
}

TEST(Png, ExportsSharedPixelsFromPackedPaletteAndGrayscale) {
    lipng::Image indexed;
    indexed.header = { u32(3), u32(1), ColorType::Indexed, u8(2), Interlace::None };
    indexed.pixels = image_bytes("\x18"_bytes);
    indexed.palette.push({ u8(0x11), u8(0x22), u8(0x33) });
    indexed.palette.push({ u8(0x44), u8(0x55), u8(0x66) });
    indexed.palette.push({ u8(0x77), u8(0x88), u8(0x99) });
    indexed.palette_alpha = image_bytes("\x00\x7f"_bytes);
    auto pixels           = lipng::to_pixels(indexed).unwrap();
    EXPECT_TRUE(pixels.format() == licolor::PixelFormat::Rgba8);
    EXPECT_EQ(pixels.stride(), usize(12));
    EXPECT_EQ(pixels.bytes(), "\x11\x22\x33\x00\x44\x55\x66\x7f\x77\x88\x99\xff"_bytes);

    lipng::Image gray;
    gray.header            = { u32(3), u32(1), ColorType::Grayscale, u8(2), Interlace::None };
    gray.pixels            = image_bytes("\x34"_bytes);
    gray.transparent_color = Some(lipng::TransparentColor { u16(1), {}, {} });
    auto expanded          = lipng::to_pixels(gray).unwrap();
    EXPECT_TRUE(expanded.format() == licolor::PixelFormat::GrayAlpha8);
    EXPECT_EQ(expanded.bytes(), "\x00\xff\xff\xff\x55\x00"_bytes);
}

TEST(Png, SharedPixelsPreserveSixteenBitChannels) {
    lipng::Image image;
    image.header = { u32(2), u32(1), ColorType::Rgb, u8(16), Interlace::None };
    image.pixels = image_bytes("\x12\x34\x56\x78\x9a\xbc\x12\x35\x56\x78\x9a\xbc"_bytes);
    image.transparent_color =
        Some(lipng::TransparentColor { u16(0x1234), u16(0x5678), u16(0x9abc) });
    auto pixels = lipng::to_pixels(image).unwrap();
    EXPECT_TRUE(pixels.format() == licolor::PixelFormat::Rgba16);
    EXPECT_EQ(pixels.stride(), usize(16));
    EXPECT_EQ(pixels.bytes(),
              "\x12\x34\x56\x78\x9a\xbc\x00\x00\x12\x35\x56\x78\x9a\xbc\xff\xff"_bytes);
    auto limited = lipng::to_pixels(image, usize(15));
    ASSERT_TRUE(limited.is_err());
    EXPECT_TRUE(limited.unwrap_err().is_LimitExceeded());
    image.transparent_color = None();
    auto direct             = lipng::to_pixels(image).unwrap();
    EXPECT_TRUE(direct.format() == licolor::PixelFormat::Rgb16);
    EXPECT_EQ(direct.bytes(), image.pixels.as_slice());
    auto moved = rstd::move(direct);
    EXPECT_EQ(moved.bytes(), image.pixels.as_slice());
    EXPECT_EQ(direct.view().width, u32());
    EXPECT_EQ(direct.view().stride, usize());
    EXPECT_TRUE(direct.view().bytes.is_empty());
}

namespace
{
struct ShortPngInput {
    slice<u8>      input;
    mut_ref<usize> read;
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::Read, ShortPngInput> : ImplBase<ShortPngInput> {
    auto read(mut_ref<u8[]> out) -> io::Result<usize> {
        auto& input = this->self();
        auto& read  = input.read.get_mut();
        auto  size  = rstd::min(usize(3), rstd::min(out.len(), input.input.len() - read));
        for (usize i {}; i < size; ++i) out[i] = input.input[read + i];
        read += size;
        return Ok(size);
    }
};
} // namespace rstd

TEST(Png, DecodeStopsAtIendWithoutReadingTheSuffix) {
    auto png = one_pixel_png();
    append_chunk(png, "IDAT"_bytes, gray_zlib);
    append_chunk(png, "IEND"_bytes, {});
    const auto size = png.len();
    png.extend_from_slice("suffix"_bytes);

    auto decoded = lipng::decode(png.as_slice()).unwrap();
    EXPECT_EQ(decoded.pixels.as_slice(), "z"_bytes);

    usize read {};
    auto  stream =
        lipng::StreamDecoder::open(ShortPngInput { png.as_slice(), mut_ref<usize>::from_ref(read) })
            .unwrap();
    array<u8, 1> row;
    ASSERT_TRUE(stream.read_row(row.as_mut_slice()).is_ok());
    EXPECT_EQ(row.as_slice(), decoded.pixels.as_slice());
    ASSERT_TRUE(stream.finish().is_ok());
    EXPECT_TRUE(stream.finish().is_ok());
    EXPECT_EQ(read, size);

    read = {};
    auto native =
        lipng::StreamDecoder::open(ShortPngInput { png.as_slice(), mut_ref<usize>::from_ref(read) })
            .unwrap();
    auto image = rstd::move(native).decode().unwrap();
    EXPECT_EQ(image.pixels.as_slice(), decoded.pixels.as_slice());
    EXPECT_EQ(read, size);
}

TEST(Png, RequireEofAndOptimizeRejectDataAfterIend) {
    auto png = one_pixel_png();
    append_chunk(png, "IDAT"_bytes, gray_zlib);
    const auto offset = png.len();
    append_chunk(png, "IEND"_bytes, {});
    const lipng::DecodeLimits strict { .require_eof = true };
    EXPECT_TRUE(lipng::decode(png.as_slice(), strict).is_ok());
    auto valid = lipng::StreamDecoder::open(rstd::io::Cursor(png.as_slice()), strict).unwrap();
    EXPECT_TRUE(valid.finish().is_ok());

    png.push(u8(0));
    auto error = lipng::Decoder::open(png.as_slice(), strict).unwrap_err();
    EXPECT_TRUE(error.is_InvalidData());
    EXPECT_EQ(error.offset(), offset);
    auto stream = lipng::StreamDecoder::open(rstd::io::Cursor(png.as_slice()), strict).unwrap();
    auto stream_error = stream.finish().unwrap_err();
    EXPECT_TRUE(stream_error.is_InvalidData());
    EXPECT_EQ(stream_error.offset(), offset);
    EXPECT_TRUE(lipng::optimize(png.as_slice()).unwrap_err().is_InvalidData());
}

TEST(Png, StreamRowsReuseHeaderAndValidateSplitIdat) {
    for (const auto& format : formats) {
        auto                 image = test_pixels(format, 13, 7, Interlace::None);
        lipng::EncodeOptions options;
        options.filter           = Filter::Paeth;
        options.idat_chunk_bytes = u32(3);
        auto  encoded            = lipng::encode(image, options).unwrap();
        auto  expected           = lipng::to_pixels(image).unwrap();
        usize read {};
        auto  source = Box<dyn<rstd::io::Read>>::make(
            ShortPngInput { encoded.as_slice(), mut_ref<usize>::from_ref(read) });
        auto decoder = lipng::StreamDecoder::open(rstd::move(source)).unwrap();
        EXPECT_EQ(decoder.info().width, image.header.width);
        EXPECT_TRUE(decoder.pixel_format() == expected.format());
        EXPECT_LT(read, encoded.len());
        Vec<u8> row;
        row.resize(expected.stride(), u8());
        for (usize y {}; y < usize(7); ++y) {
            ASSERT_TRUE(decoder.read_row(row.deref_mut()).is_ok());
            auto wanted = expected.bytes().subslice(y * expected.stride(), expected.stride());
            EXPECT_EQ(row.as_slice(), wanted);
        }
        auto finished = decoder.finish();
        ASSERT_TRUE(finished.is_ok());
        EXPECT_EQ(read, encoded.len());
        EXPECT_TRUE(decoder.finish().is_ok());
    }
}

TEST(Png, StreamColorMetadataMatchesSliceDecode) {
    auto encoded = one_pixel_png();
    append_chunk(encoded, "sRGB"_bytes, "\x00"_bytes);
    append_chunk(encoded, "gAMA"_bytes, "\x00\x00\xb1\x8f"_bytes);
    append_chunk(encoded, "IDAT"_bytes, gray_zlib);
    append_chunk(encoded, "IEND"_bytes, {});
    auto slice_decoder = lipng::Decoder::open(encoded.as_slice()).unwrap();
    auto input         = Box<dyn<rstd::io::Read>>::make(rstd::io::Cursor(encoded.as_slice()));
    auto stream        = lipng::StreamDecoder::open(rstd::move(input)).unwrap();
    EXPECT_TRUE(slice_decoder.info().srgb);
    EXPECT_TRUE(slice_decoder.info().has_gamma_or_chromaticities);
    EXPECT_TRUE(stream.info().srgb);
    EXPECT_TRUE(stream.info().has_gamma_or_chromaticities);
    EXPECT_FALSE(stream.info().has_icc_profile);
    auto decoded = rstd::move(stream).decode().unwrap();
    EXPECT_TRUE(decoded.header.srgb);
    EXPECT_EQ(decoded.ancillary[usize(0)].data.as_slice(), "\x00"_bytes);

    encoded = one_pixel_png();
    append_chunk(encoded, "iCCP"_bytes, "Profile\0\0data"_bytes);
    append_chunk(encoded, "IDAT"_bytes, gray_zlib);
    append_chunk(encoded, "IEND"_bytes, {});
    auto profile = Box<dyn<rstd::io::Read>>::make(rstd::io::Cursor(encoded.as_slice()));
    auto tagged  = lipng::StreamDecoder::open(rstd::move(profile)).unwrap();
    EXPECT_TRUE(tagged.info().has_icc_profile);
    EXPECT_FALSE(tagged.info().srgb);

    encoded = one_pixel_png();
    append_chunk(encoded, "sRGB"_bytes, "\x04"_bytes);
    append_chunk(encoded, "IDAT"_bytes, gray_zlib);
    append_chunk(encoded, "IEND"_bytes, {});
    EXPECT_TRUE(lipng::Decoder::open(encoded.as_slice()).unwrap_err().is_InvalidData());
    auto bad = Box<dyn<rstd::io::Read>>::make(rstd::io::Cursor(encoded.as_slice()));
    EXPECT_TRUE(lipng::StreamDecoder::open(rstd::move(bad)).unwrap_err().is_InvalidData());
}

TEST(Png, StreamCanInspectAnimationWithoutDecodingIt) {
    auto encoded = one_pixel_png();
    append_chunk(encoded, "acTL"_bytes, "\x00\x00\x00\x01\x00\x00\x00\x00"_bytes);
    append_chunk(encoded, "IDAT"_bytes, gray_zlib);
    append_chunk(encoded, "IEND"_bytes, {});
    auto input    = Box<dyn<rstd::io::Read>>::make(rstd::io::Cursor(encoded.as_slice()));
    auto rejected = lipng::StreamDecoder::open(rstd::move(input));
    ASSERT_TRUE(rejected.is_err());
    EXPECT_TRUE(rejected.unwrap_err().is_UnsupportedAnimation());

    auto inspect = Box<dyn<rstd::io::Read>>::make(rstd::io::Cursor(encoded.as_slice()));
    auto stream =
        lipng::StreamDecoder::open(rstd::move(inspect), { .inspect_animation = true }).unwrap();
    EXPECT_TRUE(stream.info().animated);
    array<u8, 1> row;
    EXPECT_TRUE(stream.read_row(row.as_mut_slice()).unwrap_err().is_UnsupportedAnimation());
    EXPECT_TRUE(stream.finish().unwrap_err().is_UnsupportedAnimation());
    EXPECT_TRUE(rstd::move(stream).decode().unwrap_err().is_UnsupportedAnimation());
}

TEST(Png, StreamWorkingLimitIncludesCallerReservation) {
    auto encoded = one_pixel_png();
    append_chunk(encoded, "IDAT"_bytes, gray_zlib);
    append_chunk(encoded, "IEND"_bytes, {});
    for (auto budget : { 6u, 7u }) {
        auto input  = Box<dyn<rstd::io::Read>>::make(rstd::io::Cursor(encoded.as_slice()));
        auto stream = lipng::StreamDecoder::open(rstd::move(input), {}, usize(budget)).unwrap();
        EXPECT_TRUE(stream.reserve_working_bytes(usize(8)).unwrap_err().is_LimitExceeded());
        ASSERT_TRUE(stream.reserve_working_bytes(usize(4)).is_ok());
        array<u8, 1> row;
        auto         read = stream.read_row(row.as_mut_slice());
        if (budget == 6) {
            EXPECT_TRUE(read.unwrap_err().is_LimitExceeded());
        } else {
            ASSERT_TRUE(read.is_ok());
            EXPECT_EQ(row.as_slice(), "\x7a"_bytes);
            EXPECT_TRUE(stream.reserve_working_bytes(usize(1)).unwrap_err().is_InvalidState());
            EXPECT_TRUE(stream.finish().is_ok());
        }
    }
}

TEST(Png, StreamCanChargeFixedWorkingAllocations) {
    auto encoded = one_pixel_png();
    append_chunk(encoded, "IDAT"_bytes, gray_zlib);
    append_chunk(encoded, "IEND"_bytes, {});
    const lipng::DecodeLimits limits { .account_fixed_working_bytes = true };
    const auto                workspace = licompto::ZlibDecoder::workspace_bytes();
    usize                     read {};
    auto                      source = [&] {
        return Box<dyn<rstd::io::Read>>::make(
            ShortPngInput { encoded.as_slice(), mut_ref<usize>::from_ref(read) });
    };

    auto no_stream = lipng::StreamDecoder::open(source(), limits, usize(1));
    ASSERT_TRUE(no_stream.is_err());
    EXPECT_TRUE(no_stream.unwrap_err().is_LimitExceeded());
    EXPECT_EQ(read, usize(0));
    auto no_inflater = lipng::StreamDecoder::open(source(), limits, workspace);
    ASSERT_TRUE(no_inflater.is_err());
    EXPECT_TRUE(no_inflater.unwrap_err().is_LimitExceeded());
    EXPECT_EQ(read, usize(41));

    read        = {};
    auto stream = lipng::StreamDecoder::open(source(), limits, usize(1 << 20)).unwrap();
    EXPECT_TRUE(
        stream.reserve_working_bytes(usize(1 << 20) - workspace).unwrap_err().is_LimitExceeded());
    EXPECT_TRUE(stream.reserve_working_bytes(usize(4)).is_ok());
    array<u8, 1> row;
    ASSERT_TRUE(stream.read_row(row.as_mut_slice()).is_ok());
    EXPECT_EQ(row.as_slice(), "\x7a"_bytes);
    EXPECT_TRUE(stream.finish().is_ok());
}

TEST(Png, StreamFinishDrainsLargeIdatWithRowBudget) {
    auto image = test_pixels({ ColorType::Grayscale, 8, 1 }, 31, 540, Interlace::None);
    lipng::EncodeOptions options;
    options.compression = licompto::Compression::None;
    auto encoded        = lipng::encode(image, options).unwrap();
    ASSERT_GT(encoded.len(), usize(8192));
    usize read {};
    auto  source = Box<dyn<rstd::io::Read>>::make(
        ShortPngInput { encoded.as_slice(), mut_ref<usize>::from_ref(read) });
    auto decoder = lipng::StreamDecoder::open(rstd::move(source), {}, usize(63)).unwrap();
    EXPECT_EQ(read, usize(41));
    array<u8, 31> row;
    ASSERT_TRUE(decoder.read_row(row.as_mut_slice()).is_ok());
    EXPECT_EQ(row.as_slice(), image.pixels.as_slice().subslice(usize(), usize(31)));
    EXPECT_LT(read, encoded.len());
    ASSERT_TRUE(decoder.finish().is_ok());
    EXPECT_EQ(read, encoded.len());
}

TEST(Png, StreamFinishRejectsLateCrcAndTruncation) {
    for (auto broken : { 0u, 1u, 2u }) {
        auto encoded = one_pixel_png();
        append_chunk(encoded, "IDAT"_bytes, gray_zlib);
        auto idat_end = encoded.len();
        append_chunk(encoded, "IEND"_bytes, {});
        if (broken != 0) {
            auto last     = (broken == 1 ? encoded.len() : idat_end) - usize(1);
            encoded[last] = encoded[last] ^ u8(1);
        } else {
            encoded.truncate(encoded.len() - usize(1));
        }
        usize read {};
        auto  source = Box<dyn<rstd::io::Read>>::make(
            ShortPngInput { encoded.as_slice(), mut_ref<usize>::from_ref(read) });
        auto         decoder = lipng::StreamDecoder::open(rstd::move(source)).unwrap();
        array<u8, 1> row;
        ASSERT_TRUE(decoder.read_row(row.as_mut_slice()).is_ok());
        EXPECT_EQ(row.as_slice(), "\x7a"_bytes);
        auto error = decoder.finish();
        ASSERT_TRUE(error.is_err());
        auto kind = error.unwrap_err();
        EXPECT_TRUE(broken != 0 ? kind.is_ChecksumMismatch() : kind.is_UnexpectedEof());
    }
}

TEST(Png, StreamAdam7PassRowsMatchExpandedPixels) {
    for (const auto& format : formats) {
        for (auto width : { 1u, 13u }) {
            auto image = test_pixels(format, width, 11, Interlace::Adam7);
            auto encoded =
                lipng::encode(image, { .filter = Filter::Paeth, .idat_chunk_bytes = u32(3) })
                    .unwrap();
            auto expected = lipng::to_pixels(image).unwrap();
            auto stream = lipng::StreamDecoder::open(rstd::io::Cursor(encoded.as_slice())).unwrap();
            const auto stride = expected.stride();
            const auto pixel  = licolor::pixel_bytes(stream.pixel_format());
            Vec<u8>    row, seen;
            row.resize(stride, u8());
            seen.resize(usize(width * 11), u8());
            usize count {};
            while (auto span = stream.read_pass_row(row.deref_mut()).unwrap()) {
                ASSERT_GT(span->count, u32());
                ASSERT_GT(span->step, u32());
                ASSERT_LT(span->y, image.header.height);
                for (u32 i {}; i < span->count; ++i) {
                    const auto x = span->x + span->step * i;
                    ASSERT_LT(x, image.header.width);
                    const auto offset = usize((span->y * image.header.width + x).to_primitive());
                    ASSERT_EQ(seen[offset], u8());
                    seen[offset] = u8(1);
                    EXPECT_EQ(row.as_slice().subslice(usize(i.to_primitive()) * pixel, pixel),
                              expected.bytes().subslice(offset * pixel, pixel));
                    ++count;
                }
            }
            EXPECT_EQ(count, seen.len());
            EXPECT_TRUE(stream.reserve_working_bytes(usize(1)).unwrap_err().is_InvalidState());
            EXPECT_TRUE(stream.finish().is_ok());
        }
    }
}

TEST(Png, StreamAdam7FinishUsesRowBudgetAndChecksTrailer) {
    auto          image   = test_pixels({ ColorType::Grayscale, 8, 1 }, 31, 540, Interlace::Adam7);
    auto          encoded = lipng::encode(image).unwrap();
    array<u8, 31> row;
    auto          limited =
        lipng::StreamDecoder::open(rstd::io::Cursor(encoded.as_slice()), {}, usize(62)).unwrap();
    EXPECT_TRUE(limited.read_pass_row(row.as_mut_slice()).unwrap_err().is_LimitExceeded());
    for (bool corrupt : { false, true }) {
        if (corrupt) {
            auto last     = encoded.len() - usize(1);
            encoded[last] = encoded[last] ^ u8(1);
        }
        auto stream =
            lipng::StreamDecoder::open(rstd::io::Cursor(encoded.as_slice()), {}, usize(63))
                .unwrap();
        EXPECT_TRUE(stream.read_pass_row({}).unwrap_err().is_InvalidData());
        auto first = stream.read_pass_row(row.as_mut_slice()).unwrap().unwrap();
        EXPECT_EQ(first.x, u32());
        EXPECT_EQ(first.y, u32());
        EXPECT_EQ(first.step, u32(8));
        EXPECT_EQ(first.count, u32(4));
        EXPECT_TRUE(rstd::move(stream).decode().unwrap_err().is_InvalidState());
        auto done = stream.finish();
        if (corrupt)
            EXPECT_TRUE(done.unwrap_err().is_ChecksumMismatch());
        else
            EXPECT_TRUE(done.is_ok());
    }
}

TEST(Png, StreamAdam7FinishValidatesSkippedPaletteSamples) {
    auto png = bytes("\x89PNG\r\n\x1a\n"_bytes);
    append_chunk(png, "IHDR"_bytes, "\x00\x00\x00\x03\x00\x00\x00\x01\x02\x03\x00\x00\x01"_bytes);
    append_chunk(png, "PLTE"_bytes, "\x12\x34\x56"_bytes);
    // Three one-pixel rows with nonzero padding and an invalid final index.
    auto compressed =
        licompto::compress<licompto::ZlibEncoder>("\x00\x3f\x00\x3f\x00\x7f"_bytes).unwrap();
    append_chunk(png, "IDAT"_bytes, compressed.as_slice());
    append_chunk(png, "IEND"_bytes, {});
    auto         stream = lipng::StreamDecoder::open(rstd::io::Cursor(png.as_slice())).unwrap();
    array<u8, 9> row;
    EXPECT_EQ(stream.read_pass_row(row.as_mut_slice()).unwrap().unwrap().x, u32());
    EXPECT_EQ(stream.read_pass_row(row.as_mut_slice()).unwrap().unwrap().x, u32(2));
    EXPECT_TRUE(stream.finish().unwrap_err().is_InvalidData());
    EXPECT_TRUE(stream.finish().unwrap_err().is_InvalidState());
}

TEST(Png, StreamAdam7ContinuesIntoNativeDecode) {
    auto image = test_pixels({ ColorType::Rgba, 16, 4 }, 13, 11, Interlace::Adam7);
    image.ancillary.push(
        { chunk_type("tEXt"_bytes), image_bytes("A\0before"_bytes), ChunkLocation::BeforePalette });
    image.ancillary.push(
        { chunk_type("tEXt"_bytes), image_bytes("B\0after"_bytes), ChunkLocation::AfterData });
    auto  encoded = lipng::encode(image).unwrap();
    usize read {};
    auto  source = Box<dyn<rstd::io::Read>>::make(
        ShortPngInput { encoded.as_slice(), mut_ref<usize>::from_ref(read) });
    auto decoder = lipng::StreamDecoder::open(rstd::move(source)).unwrap();
    EXPECT_EQ(decoder.info().height, u32(11));
    array<u8, 104> row;
    auto           rejected = decoder.read_row(row.as_mut_slice());
    ASSERT_TRUE(rejected.is_err());
    EXPECT_TRUE(rejected.unwrap_err().is_UnsupportedInterlace());
    auto decoded = rstd::move(decoder).decode();
    ASSERT_TRUE(decoded.is_ok());
    auto native = decoded.unwrap();
    EXPECT_EQ(native.pixels.as_slice(), image.pixels.as_slice());
    ASSERT_EQ(native.ancillary.len(), usize(2));
    EXPECT_EQ(native.ancillary[usize(0)].data.as_slice(), "A\0before"_bytes);
    EXPECT_EQ(native.ancillary[usize(1)].data.as_slice(), "B\0after"_bytes);
    EXPECT_EQ(read, encoded.len());
}

TEST(Png, StreamNativeDecodeUsesBoundedFilterStorage) {
    for (const auto interlace : { Interlace::None, Interlace::Adam7 }) {
        auto image = test_pixels({ ColorType::Grayscale, 8, 1 }, 256, 192, interlace);
        image.ancillary.push(
            { chunk_type("tEXt"_bytes), image_bytes("A\0after"_bytes), ChunkLocation::AfterData });
        auto encoded = lipng::encode(image, { .filter = Filter::Paeth }).unwrap();
        auto source  = rstd::io::Cursor(encoded.as_slice());
        auto decoder =
            lipng::StreamDecoder::open(rstd::move(source), {}, image.pixels.len() + usize(1024))
                .unwrap();
        auto decoded = rstd::move(decoder).decode();
        ASSERT_TRUE(decoded.is_ok());
        auto native = decoded.unwrap();
        EXPECT_EQ(native.pixels.as_slice(), image.pixels.as_slice());
        ASSERT_EQ(native.ancillary.len(), usize(1));
        EXPECT_EQ(native.ancillary[usize(0)].data.as_slice(), "A\0after"_bytes);
    }
}

TEST(Png, CollectsExifAndTrailingXmpAndRewritesOrientation) {
    using limediameta::PacketKind;
    auto           encoded = one_pixel_png();
    constexpr auto tiff =
        "II\x2a\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0\x06\0\0\0\0\0\0\0"_bytes;
    append_chunk(encoded, "eXIf"_bytes, tiff);
    append_chunk(encoded, "IDAT"_bytes, gray_zlib);
    append_chunk(encoded, "iTXt"_bytes, "Other\0\0\0\0\0unrelated text"_bytes);
    append_chunk(encoded, "iTXt"_bytes, "XML:com.adobe.xmp\0\0\0\0\0<x/>"_bytes);
    const auto crc = encoded.len() - 1_usize;
    append_chunk(encoded, "IEND"_bytes, {});
    auto metadata = limediameta::Metadata::collect().unwrap();
    auto stream =
        lipng::StreamDecoder::open(rstd::io::Cursor(encoded.as_slice()), { .metadata = metadata })
            .unwrap();
    EXPECT_EQ(*metadata.bytes(PacketKind::Exif), tiff);
    EXPECT_TRUE(metadata.bytes(PacketKind::Xmp).is_none());
    ASSERT_TRUE(stream.finish().is_ok());
    EXPECT_EQ(*metadata.bytes(PacketKind::Xmp), "<x/>"_bytes);
    auto other = limediameta::Metadata::collect().unwrap();
    auto image = lipng::decode(encoded.as_slice(), { .metadata = other }).unwrap();
    EXPECT_EQ(*other.bytes(PacketKind::Xmp), "<x/>"_bytes);
    auto old    = image.exif().unwrap().unwrap();
    auto edited = limediameta::Exif::from_bytes(old.with_orientation(2_u16).unwrap()).unwrap();
    ASSERT_TRUE(image.set_exif(edited).is_ok());
    auto saved   = lipng::encode(image).unwrap();
    auto changed = lipng::decode(saved.as_slice()).unwrap();
    EXPECT_EQ(*changed.exif().unwrap().unwrap().orientation(), 2_u16);
    EXPECT_EQ(*metadata.exif().unwrap().unwrap().orientation(), 6_u16);
    EXPECT_EQ(changed.ancillary.len(), 3_usize);
    EXPECT_EQ(changed.pixels.as_slice(), image.pixels.as_slice());

    encoded[crc] = encoded[crc] ^ 1_u8;
    auto failed  = limediameta::Metadata::collect().unwrap();
    auto broken =
        lipng::StreamDecoder::open(rstd::io::Cursor(encoded.as_slice()), { .metadata = failed })
            .unwrap();
    EXPECT_TRUE(broken.finish().unwrap_err().is_ChecksumMismatch());
    EXPECT_TRUE(failed.bytes(PacketKind::Xmp).is_none());
}

TEST(Png, IncrementalRowsResumeAcrossEveryByte) {
    using Status = lipng::IncrementalStep::Status;
    for (auto interlace : { Interlace::None, Interlace::Adam7 }) {
        for (const auto& format : formats) {
            auto image = test_pixels(format, 13, 11, interlace);
            auto encoded =
                lipng::encode(image, { .filter = Filter::Paeth, .idat_chunk_bytes = u32(7) })
                    .unwrap();
            auto    expected = lipng::to_pixels(image).unwrap();
            auto    decoder  = lipng::IncrementalDecoder::make().unwrap();
            Vec<u8> row;
            usize   length {}, count {};
            for (;;) {
                auto result = decoder.advance(encoded.as_slice().subslice(usize(), length),
                                              length == encoded.len(),
                                              row.deref_mut());
                ASSERT_TRUE(result.is_ok());
                const auto step = result.unwrap();
                if (step.status == Status::NeedInput) {
                    ASSERT_LT(length, encoded.len());
                    ++length;
                } else if (step.status == Status::Metadata) {
                    ASSERT_TRUE(row.is_empty());
                    ASSERT_EQ(decoder.info().width, image.header.width);
                    ASSERT_EQ(decoder.info().height, image.header.height);
                    ASSERT_LT(length, encoded.len());
                    ASSERT_TRUE(decoder.reserve_working_bytes(expected.stride()).is_ok());
                    row.resize(expected.stride(), u8());
                } else if (step.status == Status::Row) {
                    ASSERT_LT(length, encoded.len());
                    const auto pixel = licolor::pixel_bytes(decoder.pixel_format());
                    for (u32 i {}; i < step.row.count; ++i) {
                        const auto x = step.row.x + step.row.step * i;
                        const auto offset =
                            usize((step.row.y * image.header.width + x).to_primitive());
                        EXPECT_EQ(row.as_slice().subslice(usize(i.to_primitive()) * pixel, pixel),
                                  expected.bytes().subslice(offset * pixel, pixel));
                        ++count;
                    }
                } else {
                    ASSERT_EQ(length, encoded.len());
                    EXPECT_EQ(count, usize(13 * 11));
                    EXPECT_TRUE(
                        decoder.advance(encoded.as_slice(), true).unwrap_err().is_InvalidState());
                    break;
                }
            }
        }
    }
}

TEST(Png, IncrementalPreviewChecksFinalInput) {
    using Status          = lipng::IncrementalStep::Status;
    auto          image   = test_pixels({ ColorType::Grayscale, 8, 1 }, 31, 64, Interlace::Adam7);
    auto          encoded = lipng::encode(image).unwrap();
    array<u8, 31> row;
    auto          truncated = encoded.as_slice().subslice(usize(), encoded.len() - usize(1));
    auto          decoder   = lipng::IncrementalDecoder::make().unwrap();
    ASSERT_TRUE(decoder.advance(truncated, false).unwrap().status == Status::Metadata);
    ASSERT_TRUE(decoder.advance(truncated, false, row.as_mut_slice()).unwrap().status ==
                Status::Row);
    while (decoder.advance(truncated, false, row.as_mut_slice()).unwrap().status == Status::Row) {
    }
    EXPECT_TRUE(decoder.advance(truncated, true).unwrap_err().is_UnexpectedEof());

    encoded[encoded.len() - usize(1)] = encoded[encoded.len() - usize(1)] ^ u8(1);
    decoder                           = lipng::IncrementalDecoder::make().unwrap();
    for (;;) {
        auto step = decoder.advance(encoded.as_slice(), true, row.as_mut_slice());
        if (step.is_err()) {
            EXPECT_TRUE(step.unwrap_err().is_ChecksumMismatch());
            break;
        }
        auto status = step.unwrap().status;
        ASSERT_TRUE(status == Status::Metadata || status == Status::Row);
    }
    decoder = lipng::IncrementalDecoder::make({}, usize(62)).unwrap();
    ASSERT_TRUE(decoder.advance(encoded.as_slice(), true).unwrap().status == Status::Metadata);
    EXPECT_TRUE(decoder.advance(encoded.as_slice(), true, row.as_mut_slice())
                    .unwrap_err()
                    .is_LimitExceeded());
}
