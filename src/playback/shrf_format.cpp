#include "playback/shrf_format.h"

#include <cmath>
#include <cstring>

#include "util/constants.h"
#include "util/exception.h"

namespace sonare::playback {

using constants::kDegreesPerTurnD;

namespace {

uint8_t read_u8(const uint8_t* data, size_t offset) { return data[offset]; }

uint16_t read_u16(const uint8_t* data, size_t offset) {
  return static_cast<uint16_t>(static_cast<uint16_t>(data[offset]) |
                               static_cast<uint16_t>(data[offset + 1] << 8));
}

uint32_t read_u32(const uint8_t* data, size_t offset) {
  uint32_t value = 0;
  for (size_t i = 0; i < 4; ++i) value |= static_cast<uint32_t>(data[offset + i]) << (8 * i);
  return value;
}

float read_f32(const uint8_t* data, size_t offset) {
  const uint32_t bits = read_u32(data, offset);
  float value;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

int16_t read_i16(const uint8_t* data, size_t offset) {
  const uint16_t bits = read_u16(data, offset);
  int16_t value;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

void check_finite(float value, const char* name) {
  SONARE_CHECK_MSG(std::isfinite(value), ErrorCode::InvalidFormat,
                   std::string("SHRF ") + name + " is not finite: " + util::to_text(value));
}

template <typename T>
void check_header_range(const char* name, T value, T min_value, T max_value) {
  SONARE_CHECK_MSG(value >= min_value && value <= max_value, ErrorCode::InvalidFormat,
                   std::string(name) + " must be in [" + util::to_text(min_value) + ", " +
                       util::to_text(max_value) + "], got " + util::to_text(value));
}

}  // namespace

ShrfData parse_shrf(const uint8_t* data, size_t size) {
  SONARE_CHECK_MSG(data != nullptr || size == 0, ErrorCode::InvalidParameter, "SHRF data is null");
  SONARE_CHECK_MSG(size >= kShrfHeaderBytes, ErrorCode::InvalidFormat,
                   "SHRF data is smaller than the " + util::to_text(kShrfHeaderBytes) +
                       "-byte header: " + util::to_text(size) + " bytes");
  SONARE_CHECK_MSG(std::memcmp(data, "SHRF", 4) == 0, ErrorCode::InvalidFormat,
                   "SHRF magic mismatch");

  const uint16_t version = read_u16(data, 4);
  SONARE_CHECK_MSG(version == kShrfVersion, ErrorCode::InvalidFormat,
                   "SHRF version " + util::to_text(version) + " is not supported (expected " +
                       util::to_text(kShrfVersion) + ")");

  const uint8_t quant_byte = read_u8(data, 6);
  SONARE_CHECK_MSG(
      quant_byte == static_cast<uint8_t>(ShrfQuant::Float32) ||
          quant_byte == static_cast<uint8_t>(ShrfQuant::Int16),
      ErrorCode::InvalidFormat,
      "SHRF quant " + util::to_text(quant_byte) + " is neither float32 (0) nor int16 (1)");
  const ShrfQuant quant = static_cast<ShrfQuant>(quant_byte);

  ShrfHeader header;
  header.version = version;
  header.quant = quant;
  header.sample_rate = read_u32(data, 8);
  header.taps = static_cast<int>(read_u16(data, 12));
  header.n_az = static_cast<int>(read_u16(data, 14));
  header.n_el = static_cast<int>(read_u16(data, 16));
  header.az_step_deg = read_f32(data, 20);
  header.el_min_deg = read_f32(data, 24);
  header.el_step_deg = read_f32(data, 28);
  header.scale = read_f32(data, 32);

  check_finite(header.az_step_deg, "az_step");
  check_finite(header.el_min_deg, "el_min");
  check_finite(header.el_step_deg, "el_step");
  check_finite(header.scale, "scale");

  SONARE_CHECK_MSG(header.n_az >= kShrfMinAzimuths, ErrorCode::InvalidFormat,
                   "SHRF n_az " + util::to_text(header.n_az) + " is below the minimum " +
                       util::to_text(kShrfMinAzimuths));
  SONARE_CHECK_MSG(header.n_el >= 1, ErrorCode::InvalidFormat,
                   "SHRF n_el must be at least 1, got " + util::to_text(header.n_el));
  check_header_range("SHRF taps", header.taps, kShrfMinTaps, kShrfMaxTaps);
  check_header_range("SHRF sample_rate", header.sample_rate, kShrfMinSampleRate,
                     kShrfMaxSampleRate);

  const double azimuth_span =
      static_cast<double>(header.n_az) * static_cast<double>(header.az_step_deg);
  SONARE_CHECK_MSG(
      std::abs(azimuth_span - kDegreesPerTurnD) <= static_cast<double>(kShrfAzimuthSpanTolerance),
      ErrorCode::InvalidFormat,
      "SHRF n_az * az_step must span 360 degrees, got " + util::to_text(azimuth_span));

  // Several rows are indexed by (elevation - el_min) / el_step, so the grid has to ascend.
  SONARE_CHECK_MSG(
      header.n_el == 1 || header.el_step_deg > 0.0f, ErrorCode::InvalidFormat,
      "SHRF el_step must be positive when n_el > 1, got " + util::to_text(header.el_step_deg));

  SONARE_CHECK_MSG(header.scale > 0.0f, ErrorCode::InvalidFormat,
                   "SHRF scale must be positive, got " + util::to_text(header.scale));

  // The ITD table is always f32 regardless of `quant`, which governs the HRIR data only.
  const uint64_t direction_count =
      static_cast<uint64_t>(header.n_el) * static_cast<uint64_t>(header.n_az);
  const uint64_t itd_bytes = direction_count * sizeof(float);
  const uint64_t bytes_per_sample = quant == ShrfQuant::Int16 ? sizeof(int16_t) : sizeof(float);
  const uint64_t hrir_bytes =
      direction_count * 2 * static_cast<uint64_t>(header.taps) * bytes_per_sample;
  const uint64_t expected_size = kShrfHeaderBytes + itd_bytes + hrir_bytes;
  SONARE_CHECK_MSG(static_cast<uint64_t>(size) == expected_size, ErrorCode::InvalidFormat,
                   "SHRF size mismatch: expected " + util::to_text(expected_size) + " bytes, got " +
                       util::to_text(size));

  ShrfData result;
  result.header = header;

  result.itd.resize(static_cast<size_t>(direction_count));
  const double max_itd_samples = kMaxShrfItdSeconds * static_cast<double>(header.sample_rate);
  size_t offset = kShrfHeaderBytes;
  for (size_t i = 0; i < result.itd.size(); ++i) {
    const float value = read_f32(data, offset);
    check_finite(value, "ITD value");
    SONARE_CHECK_MSG(std::fabs(static_cast<double>(value)) <= max_itd_samples,
                     ErrorCode::InvalidFormat,
                     "SHRF ITD value must be in [-" + util::to_text(max_itd_samples) + ", " +
                         util::to_text(max_itd_samples) + "] samples: " + util::to_text(value));
    result.itd[i] = value;
    offset += sizeof(float);
  }

  result.hrir.resize(static_cast<size_t>(direction_count * 2 * static_cast<uint64_t>(header.taps)));
  for (size_t i = 0; i < result.hrir.size(); ++i) {
    if (quant == ShrfQuant::Int16) {
      const float value = static_cast<float>(read_i16(data, offset)) * header.scale;
      check_finite(value, "HRIR sample");
      result.hrir[i] = value;
      offset += sizeof(int16_t);
    } else {
      const float value = read_f32(data, offset);
      check_finite(value, "HRIR sample");
      result.hrir[i] = value;
      offset += sizeof(float);
    }
  }

  return result;
}

}  // namespace sonare::playback
