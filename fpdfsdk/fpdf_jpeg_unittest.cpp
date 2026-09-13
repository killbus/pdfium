// Copyright 2026 The PDFium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "public/fpdf_jpeg.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include <array>
#include <optional>
#include <utility>
#include <vector>

#include "testing/gtest/include/gtest/gtest.h"

namespace {

using SamplingFactors =
    std::array<std::pair<uint8_t, uint8_t>, 3>;

std::optional<SamplingFactors> ParseSamplingFactors(const uint8_t* bytes,
                                                    size_t size) {
  if (!bytes || size < 4 || bytes[0] != 0xff || bytes[1] != 0xd8)
    return std::nullopt;

  size_t offset = 2;
  while (offset < size) {
    if (bytes[offset++] != 0xff)
      return std::nullopt;
    while (offset < size && bytes[offset] == 0xff)
      ++offset;
    if (offset >= size)
      return std::nullopt;
    const uint8_t marker = bytes[offset++];
    if (marker == 0xd9)
      break;
    if (marker == 0x00 || marker == 0x01 ||
        (marker >= 0xd0 && marker <= 0xd8)) {
      continue;
    }
    if (offset + 2 > size)
      return std::nullopt;
    const size_t length = (static_cast<size_t>(bytes[offset]) << 8) |
                          static_cast<size_t>(bytes[offset + 1]);
    if (length < 2 || length > size - offset)
      return std::nullopt;
    const bool is_sof = marker == 0xc0 || marker == 0xc1 || marker == 0xc2 ||
                        marker == 0xc3 || marker == 0xc5 || marker == 0xc6 ||
                        marker == 0xc7 || marker == 0xc9 || marker == 0xca ||
                        marker == 0xcb || marker == 0xcd || marker == 0xce ||
                        marker == 0xcf;
    if (is_sof) {
      if (length != 17 || bytes[offset + 7] != 3)
        return std::nullopt;
      SamplingFactors factors;
      for (size_t component = 0; component < factors.size(); ++component) {
        const uint8_t sampling = bytes[offset + 9 + component * 3];
        factors[component] = {static_cast<uint8_t>(sampling >> 4),
                              static_cast<uint8_t>(sampling & 0x0f)};
      }
      return factors;
    }
    if (marker == 0xda)
      break;
    offset += length;
  }
  return std::nullopt;
}

std::vector<uint8_t> MakeRgbaImage(int width, int height) {
  std::vector<uint8_t> rgba(width * height * 4);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const size_t offset = static_cast<size_t>(y * width + x) * 4;
      rgba[offset] = static_cast<uint8_t>(x * 37 + y * 11);
      rgba[offset + 1] = static_cast<uint8_t>(x * 13 + y * 29);
      rgba[offset + 2] = static_cast<uint8_t>(x * 3 + y * 47);
      rgba[offset + 3] = 0xff;
    }
  }
  return rgba;
}

SamplingFactors EncodeAndReadSampling(EPDF_JPEG_SUBSAMPLING subsampling) {
  constexpr int kWidth = 17;
  constexpr int kHeight = 13;
  std::vector<uint8_t> rgba = MakeRgbaImage(kWidth, kHeight);
  uint8_t* output = nullptr;
  const size_t size = EPDF_JPEG_EncodeRGBAWithSubsampling(
      rgba.data(), kWidth, kHeight, kWidth * 4, 95, subsampling, &output);
  EXPECT_GT(size, 0u);
  EXPECT_NE(output, nullptr);
  const std::optional<SamplingFactors> factors =
      ParseSamplingFactors(output, size);
  free(output);
  EXPECT_TRUE(factors.has_value());
  return factors.value_or(SamplingFactors{});
}

TEST(FPDFJpegTest, ExistingRgbaApiPreservesDefault420Sampling) {
  constexpr int kWidth = 17;
  constexpr int kHeight = 13;
  std::vector<uint8_t> rgba = MakeRgbaImage(kWidth, kHeight);
  uint8_t* output = nullptr;
  const size_t size = EPDF_JPEG_EncodeRGBA(
      rgba.data(), kWidth, kHeight, kWidth * 4, 95, &output);
  ASSERT_GT(size, 0u);
  ASSERT_NE(output, nullptr);
  const std::optional<SamplingFactors> factors =
      ParseSamplingFactors(output, size);
  free(output);
  ASSERT_TRUE(factors.has_value());
  EXPECT_EQ(*factors, (SamplingFactors{{{2, 2}, {1, 1}, {1, 1}}}));
}

TEST(FPDFJpegTest, ExistingRgbaApiPreservesInvalidInputPointerBehavior) {
  uint8_t* const sentinel = reinterpret_cast<uint8_t*>(1);
  uint8_t* output = sentinel;
  EXPECT_EQ(EPDF_JPEG_EncodeRGBA(nullptr, 1, 1, 4, 95, &output), 0u);
  EXPECT_EQ(output, sentinel);
}

TEST(FPDFJpegTest, ExplicitSubsamplingModesSetExpectedFactors) {
  EXPECT_EQ(EncodeAndReadSampling(EPDF_JPEG_SUBSAMPLING_DEFAULT),
            (SamplingFactors{{{2, 2}, {1, 1}, {1, 1}}}));
  EXPECT_EQ(EncodeAndReadSampling(EPDF_JPEG_SUBSAMPLING_444),
            (SamplingFactors{{{1, 1}, {1, 1}, {1, 1}}}));
  EXPECT_EQ(EncodeAndReadSampling(EPDF_JPEG_SUBSAMPLING_422),
            (SamplingFactors{{{2, 1}, {1, 1}, {1, 1}}}));
  EXPECT_EQ(EncodeAndReadSampling(EPDF_JPEG_SUBSAMPLING_420),
            (SamplingFactors{{{2, 2}, {1, 1}, {1, 1}}}));
}

TEST(FPDFJpegTest, InvalidSubsamplingFailsClosed) {
  std::vector<uint8_t> rgba = MakeRgbaImage(2, 2);
  uint8_t* output = reinterpret_cast<uint8_t*>(1);
  EXPECT_EQ(EPDF_JPEG_EncodeRGBAWithSubsampling(
                rgba.data(), 2, 2, 8, 95,
                static_cast<EPDF_JPEG_SUBSAMPLING>(99), &output),
            0u);
  EXPECT_EQ(output, nullptr);
}

}  // namespace
