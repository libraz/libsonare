/// @file struct_extent_test.cpp
/// @brief The struct_extent read helpers at every accepted and refused size.

#include "c_api/struct_extent.h"

#include <sonare/sonare_c.h>

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

/// A struct that shipped at three sizes: 8 (a), 16 (b), 24 (c, d).
struct ExtentV3 {
  uint32_t struct_size;
  int32_t a;
  double b;
  int32_t c;
  int32_t d;
};

/// A struct embedded by value in ExtentOuter.
struct ExtentInner {
  uint32_t struct_size;
  float x;
};

struct ExtentOuter {
  uint32_t struct_size;
  ExtentInner inner;
  int32_t next;
};

template <>
struct StructTraits<ExtentV3> {
  static constexpr const char* kName = "ExtentV3";
  static constexpr const char* kInitName = "extent_v3_init";
  static constexpr uint32_t kReleased[] = {8, 16, 24};
  static constexpr size_t kReleasedCount = 3;
  static constexpr bool kGrowable = true;
  static void init_defaults(ExtentV3* p) noexcept {
    p->struct_size = static_cast<uint32_t>(sizeof(ExtentV3));
    p->a = 1;
    p->b = 2.5;
    p->c = 7;
    p->d = 0;
  }
};

template <>
struct StructTraits<ExtentInner> {
  static constexpr const char* kName = "ExtentInner";
  static constexpr const char* kInitName = "extent_inner_init";
  static constexpr uint32_t kReleased[] = {8};
  static constexpr size_t kReleasedCount = 1;
  static constexpr bool kGrowable = false;
  static void init_defaults(ExtentInner* p) noexcept {
    p->struct_size = static_cast<uint32_t>(sizeof(ExtentInner));
    p->x = 0.5f;
  }
};

namespace {

using sonare::ErrorCode;
using sonare::SonareParameterRefusal;
using sonare_c_detail::OutStatus;

static_assert(sizeof(ExtentV3) == 24, "the synthetic layout must match its released sizes");
constexpr uint32_t kMin = 8;
constexpr uint32_t kS = sizeof(ExtentV3);
const char* const kInitPredicate = "must be set by extent_v3_init";
const char* const kExcessPredicate =
    "must leave bytes past 24 zero: this library does not read them";

template <class F>
std::optional<SonareParameterRefusal> refusal_of(F&& f) {
  try {
    f();
  } catch (const SonareParameterRefusal& refusal) {
    return refusal;
  }
  return std::nullopt;
}

void require_refusal(const std::optional<SonareParameterRefusal>& refusal, ErrorCode code,
                     const std::string& subject, const std::string& predicate) {
  REQUIRE(refusal.has_value());
  CHECK(refusal->code() == code);
  CHECK(refusal->subject() == subject);
  CHECK(refusal->predicate() == predicate);
}

/// A full-size image with caller values in every field.
ExtentV3 caller_image() {
  ExtentV3 v;
  std::memset(&v, 0, sizeof v);
  v.struct_size = kS;
  v.a = 41;
  v.b = -3.25;
  v.c = 99;
  v.d = 5;
  return v;
}

/// A heap region of exactly @p n bytes holding the first bytes of @p image with struct_size n,
/// so ASan reports any read past n.
std::unique_ptr<unsigned char[]> exact_region(const ExtentV3& image, uint32_t n) {
  std::unique_ptr<unsigned char[]> region(new unsigned char[n < 4 ? 4 : n]);
  std::memset(region.get(), 0, n < 4 ? 4 : n);
  std::memcpy(region.get(), &image, n < sizeof image ? n : sizeof image);
  std::memcpy(region.get(), &n, sizeof n);
  return region;
}

const ExtentV3* as_v3(const unsigned char* p) { return reinterpret_cast<const ExtentV3*>(p); }

/// Writes struct_size @p n at the front of an aligned buffer of at least n bytes, zero elsewhere.
struct Oversized {
  alignas(ExtentV3) unsigned char bytes[sonare_c_detail::kMaxStructSize + 64];
  explicit Oversized(uint32_t n) {
    std::memset(bytes, 0, sizeof bytes);
    const ExtentV3 image = caller_image();
    std::memcpy(bytes, &image, sizeof image);
    std::memcpy(bytes, &n, sizeof n);
  }
  const ExtentV3* get() const { return as_v3(bytes); }
};

void fill_stack() {
  volatile unsigned char scratch[4096];
  for (size_t i = 0; i < sizeof scratch; ++i) scratch[i] = 0xFF;
}

/// Dirties the stack below the caller so an uninitialized local would read as 0xFF; called
/// through a volatile pointer so it is not inlined away.
void (*volatile dirty_stack)() = fill_stack;

}  // namespace

TEST_CASE("read_struct refuses a struct_size below the first release without reading past it",
          "[struct_extent]") {
  const ExtentV3 image = caller_image();
  for (uint32_t n : {0u, 1u, 2u, 3u, kMin - 1}) {
    auto region = exact_region(image, n);
    require_refusal(refusal_of([&] { sonare_c_detail::read_struct(as_v3(region.get()), "opts"); }),
                    ErrorCode::InvalidParameter, "opts.struct_size", kInitPredicate);
  }
}

TEST_CASE("read_struct at the first released size completes the tail from the defaults",
          "[struct_extent]") {
  const ExtentV3 image = caller_image();
  auto region = exact_region(image, kMin);
  dirty_stack();
  const ExtentV3 got = sonare_c_detail::read_struct(as_v3(region.get()), "opts");
  ExtentV3 expected;
  std::memset(&expected, 0, sizeof expected);
  StructTraits<ExtentV3>::init_defaults(&expected);
  expected.a = image.a;
  CHECK(got.struct_size == kS);
  CHECK(got.a == expected.a);
  CHECK(got.b == expected.b);
  CHECK(got.c == expected.c);
  CHECK(got.d == expected.d);
  CHECK(std::memcmp(&got, &expected, sizeof got) == 0);
}

TEST_CASE("read_struct at a middle released size copies up to that size", "[struct_extent]") {
  const ExtentV3 image = caller_image();
  auto region = exact_region(image, 16);
  const ExtentV3 got = sonare_c_detail::read_struct(as_v3(region.get()), "opts");
  CHECK(got.struct_size == kS);
  CHECK(got.a == image.a);
  CHECK(got.b == image.b);
  CHECK(got.c == 7);
  CHECK(got.d == 0);
}

TEST_CASE("read_struct refuses an unreleased size between the first and the current",
          "[struct_extent]") {
  const ExtentV3 image = caller_image();
  // 12 cuts b in half; 20 is the boundary after c, which no release ended at.
  for (uint32_t n : {12u, 20u}) {
    auto region = exact_region(image, n);
    require_refusal(refusal_of([&] { sonare_c_detail::read_struct(as_v3(region.get()), "opts"); }),
                    ErrorCode::InvalidParameter, "opts.struct_size", kInitPredicate);
  }
}

TEST_CASE("read_struct at sizeof copies every field", "[struct_extent]") {
  const ExtentV3 image = caller_image();
  auto region = exact_region(image, kS);
  const ExtentV3 got = sonare_c_detail::read_struct(as_v3(region.get()), "opts");
  CHECK(std::memcmp(&got, &image, sizeof got) == 0);
}

TEST_CASE("read_struct accepts a zero excess up to 4096 and refuses past it", "[struct_extent]") {
  for (uint32_t k = 1; k <= 7; ++k) {
    const Oversized buffer(kS + k);
    const ExtentV3 got = sonare_c_detail::read_struct(buffer.get(), "opts");
    CHECK(got.struct_size == kS);
    CHECK(got.c == 99);
  }
  const Oversized at_limit(sonare_c_detail::kMaxStructSize);
  CHECK(sonare_c_detail::read_struct(at_limit.get(), "opts").d == 5);
  for (uint32_t n : {sonare_c_detail::kMaxStructSize + 1, std::numeric_limits<uint32_t>::max()}) {
    const Oversized buffer(n);
    require_refusal(refusal_of([&] { sonare_c_detail::read_struct(buffer.get(), "opts"); }),
                    ErrorCode::InvalidParameter, "opts.struct_size", kInitPredicate);
  }
}

TEST_CASE("the largest accepted struct_size with a zero excess is 4096", "[struct_extent]") {
  uint32_t lo = kS;        // accepted
  uint32_t hi = 1u << 20;  // refused
  while (hi - lo > 1) {
    const uint32_t mid = lo + (hi - lo) / 2;
    const Oversized buffer(mid);
    const bool accepted =
        !refusal_of([&] { sonare_c_detail::read_struct(buffer.get(), "opts"); }).has_value();
    (accepted ? lo : hi) = mid;
  }
  CHECK(lo == sonare_c_detail::kMaxStructSize);
}

TEST_CASE("read_struct refuses a nonzero excess byte at either end as not supported",
          "[struct_extent]") {
  const uint32_t n = kS + 16;
  for (uint32_t at : {kS, n - 1}) {
    Oversized buffer(n);
    buffer.bytes[at] = 1;
    require_refusal(refusal_of([&] { sonare_c_detail::read_struct(buffer.get(), "opts"); }),
                    ErrorCode::NotSupported, "opts.struct_size", kExcessPredicate);
  }
}

TEST_CASE("read_struct reads an unaligned struct through memcpy", "[struct_extent]") {
  alignas(ExtentV3) unsigned char buffer[sizeof(ExtentV3) + 1];
  const ExtentV3 image = caller_image();
  std::memcpy(buffer + 1, &image, sizeof image);
  const ExtentV3 got = sonare_c_detail::read_struct(as_v3(buffer + 1), "opts");
  CHECK(std::memcmp(&got, &image, sizeof got) == 0);
}

TEST_CASE(
    "read_struct refuses NULL under the subject and read_struct_or_default reads it as the "
    "defaults",
    "[struct_extent]") {
  require_refusal(refusal_of([] { sonare_c_detail::read_struct<ExtentV3>(nullptr, "opts"); }),
                  ErrorCode::InvalidParameter, "opts", sonare::util::refusal::kNonNullPredicate);
  const ExtentV3 got = sonare_c_detail::read_struct_or_default<ExtentV3>(nullptr, "opts");
  CHECK(got.struct_size == kS);
  CHECK(got.a == 1);
  CHECK(got.b == 2.5);
  CHECK(got.c == 7);
  CHECK(got.d == 0);

  const ExtentV3 image = caller_image();
  CHECK(sonare_c_detail::read_struct_or_default(&image, "opts").a == 41);
}

TEST_CASE("try_read_struct judges as read_struct does without throwing", "[struct_extent]") {
  static_assert(noexcept(sonare_c_detail::try_read_struct<ExtentV3>(nullptr, nullptr)),
                "try_read_struct must not throw");
  const ExtentV3 image = caller_image();
  ExtentV3 out;
  std::memset(&out, 0, sizeof out);

  auto min_region = exact_region(image, kMin);
  CHECK(sonare_c_detail::try_read_struct(as_v3(min_region.get()), &out) == SONARE_OK);
  CHECK(out.a == 41);
  CHECK(out.c == 7);

  CHECK(sonare_c_detail::try_read_struct(&image, &out) == SONARE_OK);
  CHECK(out.c == 99);

  const Oversized zero_excess(kS + 8);
  CHECK(sonare_c_detail::try_read_struct(zero_excess.get(), &out) == SONARE_OK);

  out.a = -1;
  Oversized nonzero_excess(kS + 8);
  nonzero_excess.bytes[kS + 3] = 0x10;
  CHECK(sonare_c_detail::try_read_struct(nonzero_excess.get(), &out) == SONARE_ERROR_NOT_SUPPORTED);
  auto zero_region = exact_region(image, 0);
  CHECK(sonare_c_detail::try_read_struct(as_v3(zero_region.get()), &out) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(sonare_c_detail::try_read_struct<ExtentV3>(nullptr, &out) ==
        SONARE_ERROR_INVALID_PARAMETER);
  CHECK(out.a == -1);
}

TEST_CASE("read_struct_array with count 0 reads nothing", "[struct_extent]") {
  CHECK(sonare_c_detail::read_struct_array<ExtentV3>(nullptr, 0, "items").empty());
  auto zero_region = exact_region(caller_image(), 0);
  CHECK(sonare_c_detail::read_struct_array(as_v3(zero_region.get()), 0, "items").empty());
}

TEST_CASE("read_struct_array refuses NULL with a nonzero count", "[struct_extent]") {
  require_refusal(
      refusal_of([] { sonare_c_detail::read_struct_array<ExtentV3>(nullptr, 2, "items"); }),
      ErrorCode::InvalidParameter, "items", sonare::util::refusal::kNonNullPredicate);
}

namespace {

/// @p count elements of @p stride bytes at @p offset into an aligned buffer, element i carrying
/// a = 10 + i and struct_size @p stride.
struct StridedArray {
  std::vector<unsigned char> storage;
  size_t offset;
  uint32_t stride;
  StridedArray(uint32_t stride_bytes, size_t count, size_t offset_bytes = 0)
      : storage(stride_bytes * count + offset_bytes + alignof(ExtentV3), 0),
        offset(offset_bytes),
        stride(stride_bytes) {
    const size_t misalign = reinterpret_cast<uintptr_t>(storage.data()) % alignof(ExtentV3);
    offset += misalign == 0 ? 0 : alignof(ExtentV3) - misalign;
    for (size_t i = 0; i < count; ++i) {
      ExtentV3 image = caller_image();
      image.a = static_cast<int32_t>(10 + i);
      std::memcpy(element(i), &image, stride < sizeof image ? stride : sizeof image);
      set_size(i, stride);
    }
  }
  unsigned char* element(size_t i) { return storage.data() + offset + i * stride; }
  void set_size(size_t i, uint32_t n) { std::memcpy(element(i), &n, sizeof n); }
  const ExtentV3* get() { return as_v3(element(0)); }
};

}  // namespace

TEST_CASE("read_struct_array refuses element 0 below the first release", "[struct_extent]") {
  StridedArray array(kMin, 2);
  array.set_size(0, kMin - 1);
  require_refusal(refusal_of([&] { sonare_c_detail::read_struct_array(array.get(), 2, "items"); }),
                  ErrorCode::InvalidParameter, "items[0].struct_size", kInitPredicate);
}

TEST_CASE("read_struct_array reads every element at the caller's stride", "[struct_extent]") {
  StridedArray array(kMin, 3);
  const std::vector<ExtentV3> got = sonare_c_detail::read_struct_array(array.get(), 3, "items");
  REQUIRE(got.size() == 3);
  for (size_t i = 0; i < 3; ++i) {
    CHECK(got[i].struct_size == kS);
    CHECK(got[i].a == static_cast<int32_t>(10 + i));
    CHECK(got[i].b == 2.5);
    CHECK(got[i].c == 7);
  }
}

TEST_CASE("read_struct_array refuses an element whose struct_size differs from element 0",
          "[struct_extent]") {
  for (uint32_t n : {kMin, kS + 8}) {
    StridedArray array(16, 3);
    array.set_size(1, n);
    require_refusal(
        refusal_of([&] { sonare_c_detail::read_struct_array(array.get(), 3, "items"); }),
        ErrorCode::InvalidParameter, "items[1].struct_size", "must equal items[0].struct_size");
  }
}

TEST_CASE("read_struct_array refuses a nonzero excess on a later element", "[struct_extent]") {
  StridedArray array(kS + 8, 3);
  array.element(2)[kS + 7] = 1;
  require_refusal(refusal_of([&] { sonare_c_detail::read_struct_array(array.get(), 3, "items"); }),
                  ErrorCode::NotSupported, "items[2].struct_size", kExcessPredicate);
}

TEST_CASE("read_struct_array reads a stride that is not a multiple of the alignment",
          "[struct_extent]") {
  StridedArray array(kS + 1, 3, 1);
  const std::vector<ExtentV3> got = sonare_c_detail::read_struct_array(array.get(), 3, "items");
  REQUIRE(got.size() == 3);
  for (size_t i = 0; i < 3; ++i) {
    CHECK(got[i].a == static_cast<int32_t>(10 + i));
    CHECK(got[i].d == 5);
  }
}

TEST_CASE("read_struct_array refuses a count whose span overflows", "[struct_extent]") {
  StridedArray array(kMin, 1);
  const size_t count = std::numeric_limits<size_t>::max() / kMin + 1;
  const auto refusal =
      refusal_of([&] { sonare_c_detail::read_struct_array(array.get(), count, "items"); });
  REQUIRE(refusal.has_value());
  CHECK(refusal->code() == ErrorCode::InvalidParameter);
  CHECK(refusal->subject() == "items");
}

TEST_CASE("check_nested_exact accepts only sizeof of the embedded struct", "[struct_extent]") {
  ExtentOuter outer;
  std::memset(&outer, 0, sizeof outer);
  outer.struct_size = sizeof outer;
  StructTraits<ExtentInner>::init_defaults(&outer.inner);
  outer.next = 3;
  CHECK_FALSE(refusal_of([&] {
                sonare_c_detail::check_nested_exact(outer.inner, "spec.inner");
              }).has_value());
  for (uint32_t n : {0u, static_cast<uint32_t>(sizeof(ExtentInner) + 8)}) {
    outer.inner.struct_size = n;
    require_refusal(
        refusal_of([&] { sonare_c_detail::check_nested_exact(outer.inner, "spec.inner"); }),
        ErrorCode::InvalidParameter, "spec.inner.struct_size", "must be set by extent_inner_init");
  }
}

TEST_CASE("init_prefix writes the defaults up to n and nothing past it", "[struct_extent]") {
  alignas(ExtentV3) unsigned char buffer[kS + 32];
  std::memset(buffer, 0xFF, sizeof buffer);
  auto* p = reinterpret_cast<ExtentV3*>(buffer);
  sonare_c_detail::init_prefix(p, kMin);
  uint32_t size = 0;
  int32_t a = 0;
  std::memcpy(&size, buffer, sizeof size);
  std::memcpy(&a, buffer + offsetof(ExtentV3, a), sizeof a);
  CHECK(size == kMin);
  CHECK(a == 1);
  for (size_t i = kMin; i < sizeof buffer; ++i) CHECK(buffer[i] == 0xFF);

  std::memset(buffer, 0xFF, sizeof buffer);
  sonare_c_detail::init_prefix(p, kS + 8);
  std::memcpy(&size, buffer, sizeof size);
  CHECK(size == kS + 8);
  CHECK(p->c == 7);
  for (size_t i = kS; i < kS + 8; ++i) CHECK(buffer[i] == 0);
  for (size_t i = kS + 8; i < sizeof buffer; ++i) CHECK(buffer[i] == 0xFF);
  // An oversized prefix reads back through read_struct.
  CHECK(sonare_c_detail::read_struct(p, "opts").c == 7);
}

TEST_CASE("out_accept judges the struct_size alone", "[struct_extent]") {
  Oversized buffer(kMin - 1);
  CHECK(sonare_c_detail::out_accept(buffer.get()) == OutStatus::kTooSmall);
  for (uint32_t n : {kMin, 16u, 20u, kS, kS + 16, sonare_c_detail::kMaxStructSize}) {
    Oversized accepted(n);
    accepted.bytes[kS] = 0x7F;  // the caller's excess is not inspected
    CHECK(sonare_c_detail::out_accept(accepted.get()) == OutStatus::kAccepted);
  }
  Oversized oversize(sonare_c_detail::kMaxStructSize + 1);
  CHECK(sonare_c_detail::out_accept(oversize.get()) == OutStatus::kOversize);
}

TEST_CASE("write_struct_out stays within the caller's struct_size and keeps it",
          "[struct_extent]") {
  ExtentV3 value = caller_image();
  value.struct_size = kS;

  alignas(ExtentV3) unsigned char small[kS + 8];
  std::memset(small, 0xAB, sizeof small);
  std::memcpy(small, &kMin, sizeof kMin);
  auto* small_out = reinterpret_cast<ExtentV3*>(small);
  REQUIRE(sonare_c_detail::out_accept(small_out) == OutStatus::kAccepted);
  sonare_c_detail::write_struct_out(small_out, value);
  uint32_t size = 0;
  int32_t a = 0;
  std::memcpy(&size, small, sizeof size);
  std::memcpy(&a, small + offsetof(ExtentV3, a), sizeof a);
  CHECK(size == kMin);
  CHECK(a == 41);
  for (size_t i = kMin; i < sizeof small; ++i) CHECK(small[i] == 0xAB);

  Oversized large(kS + 16);
  std::memset(large.bytes + kS, 0x5A, 16);
  std::memset(large.bytes + kS + 16, 0xCD, 8);
  auto* large_out = reinterpret_cast<ExtentV3*>(large.bytes);
  REQUIRE(sonare_c_detail::out_accept(large_out) == OutStatus::kAccepted);
  value.d = 77;
  sonare_c_detail::write_struct_out(large_out, value);
  CHECK(large_out->struct_size == kS + 16);
  CHECK(large_out->d == 77);
  for (size_t i = kS; i < kS + 16; ++i) CHECK(large.bytes[i] == 0x5A);
  for (size_t i = kS + 16; i < kS + 24; ++i) CHECK(large.bytes[i] == 0xCD);
}
