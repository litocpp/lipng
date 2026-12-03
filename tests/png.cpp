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

TEST(Png, TransparencyAndAncillaryPlacement) {
    auto image = test_pixels({ ColorType::Rgb, 16, 3 }, 2, 3, Interlace::None);
    image.transparent_color =
        Some(lipng::TransparentColor { u16(0x1234), u16(0x5678), u16(0x9abc) });
    image.palette.push({ u8(43), u8(54), u8(65) });
    image.ancillary.push({ chunk_type("gAMA"_bytes),
                           bytes("\x00\x00\xb1\x8f"_bytes),
                           ChunkLocation::BeforePalette });
    image.ancillary.push(
        { chunk_type("tEXt"_bytes), bytes("Name\0before"_bytes), ChunkLocation::BeforeData });
    image.ancillary.push(
        { chunk_type("vpAg"_bytes), bytes("after"_bytes), ChunkLocation::AfterData });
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
        { chunk_type("tEXt"_bytes), bytes("Name\0keep"_bytes), ChunkLocation::AfterData });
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
