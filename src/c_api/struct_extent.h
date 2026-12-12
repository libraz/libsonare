#pragma once

/// @file struct_extent.h
/// @brief Reads and writes caller-sized C structs by their @c struct_size.
/// @details An input struct is accepted at any size a release shipped (StructTraits::kReleased),
///          or above this build's sizeof when every byte past sizeof is zero, up to
///          kMaxStructSize. A shorter released size is completed from init_defaults, whose added
///          fields are all-zero and mean the behaviour before they existed. Every read copies
///          into a normalized value whose @c struct_size is sizeof(T); a caller uses only that
///          copy, never the raw pointer. @c struct_size is read with memcpy, so neither a single
///          struct nor an array element has to be aligned. An array's stride is the
///          @c struct_size of element 0 and every element must carry the same one. A caller-sized
///          output is accepted from the first released size up and written to at most its own
///          @c struct_size, never past it.

#include <sonare/sonare_c.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

#include "c_api/struct_sizes.inc"
#include "util/exception.h"
#include "util/refusal_predicates.h"
#include "util/types.h"

namespace sonare_c_detail {

/// @brief The largest @c struct_size any caller-sized struct may carry.
inline constexpr uint32_t kMaxStructSize = 4096;

namespace struct_extent_internal {

/// @brief The outcome of judging one struct image by its @c struct_size.
struct Verdict {
  SonareError code;   ///< SONARE_OK, SONARE_ERROR_INVALID_PARAMETER or SONARE_ERROR_NOT_SUPPORTED.
  uint32_t size;      ///< The @c struct_size read.
  size_t copy_bytes;  ///< Bytes to copy into the normalized value when accepted.
};

template <class T>
uint32_t load_struct_size(const void* base) noexcept {
  static_assert(std::is_same<decltype(T::struct_size), uint32_t>::value,
                "struct_size must be uint32_t");
  uint32_t n = 0;
  std::memcpy(&n, static_cast<const unsigned char*>(base) + offsetof(T, struct_size), sizeof n);
  return n;
}

template <class T>
bool is_released_size(uint32_t n) noexcept {
  for (size_t i = 0; i < StructTraits<T>::kReleasedCount; ++i) {
    if (StructTraits<T>::kReleased[i] == n) return true;
  }
  return false;
}

/// @brief Judges the struct image at @p base; reads past @c struct_size only once it is in range.
template <class T>
Verdict judge(const void* base) noexcept {
  const uint32_t n = load_struct_size<T>(base);
  if (n == sizeof(T) || is_released_size<T>(n)) {
    return {SONARE_OK, n, n < sizeof(T) ? n : sizeof(T)};
  }
  if (n > sizeof(T) && n <= kMaxStructSize) {
    const auto* bytes = static_cast<const unsigned char*>(base);
    for (size_t i = sizeof(T); i < n; ++i) {
      if (bytes[i] != 0) return {SONARE_ERROR_NOT_SUPPORTED, n, 0};
    }
    return {SONARE_OK, n, sizeof(T)};
  }
  return {SONARE_ERROR_INVALID_PARAMETER, n, 0};
}

/// @brief The default value of T: zero-filled, then init_defaults.
template <class T>
T defaults() noexcept {
  T value;
  std::memset(&value, 0, sizeof value);
  StructTraits<T>::init_defaults(&value);
  return value;
}

/// @brief The normalized value of an accepted image: defaults overlaid by the caller's bytes.
template <class T>
T normalized(const void* base, size_t copy_bytes) noexcept {
  T value = defaults<T>();
  std::memcpy(&value, base, copy_bytes);
  value.struct_size = static_cast<uint32_t>(sizeof(T));
  return value;
}

/// @brief Throws the refusal for a judged-and-refused image under "<subject>.struct_size".
template <class T>
[[noreturn]] void refuse_extent(const Verdict& verdict, const std::string& subject) {
  if (verdict.code == SONARE_ERROR_NOT_SUPPORTED) {
    throw sonare::SonareParameterRefusal::predicate(
        sonare::ErrorCode::NotSupported, subject + ".struct_size",
        "must leave bytes past " + std::to_string(sizeof(T)) +
            " zero: this library does not read them");
  }
  throw sonare::SonareParameterRefusal::predicate(
      sonare::ErrorCode::InvalidParameter, subject + ".struct_size",
      std::string("must be set by ") + StructTraits<T>::kInitName);
}

}  // namespace struct_extent_internal

/// @brief Reads a caller-filled input struct, returning its normalized copy.
/// @throws sonare::SonareParameterRefusal InvalidParameter "<subject>" when @p in is NULL;
///         InvalidParameter "<subject>.struct_size" for a size not accepted; NotSupported
///         "<subject>.struct_size" for nonzero bytes past sizeof(T).
template <class T>
T read_struct(const T* in, const std::string& subject) {
  namespace sx = struct_extent_internal;
  if (in == nullptr) {
    throw sonare::SonareParameterRefusal::predicate(sonare::ErrorCode::InvalidParameter, subject,
                                                    sonare::util::refusal::kNonNullPredicate);
  }
  const sx::Verdict verdict = sx::judge<T>(in);
  if (verdict.code != SONARE_OK) sx::refuse_extent<T>(verdict, subject);
  return sx::normalized<T>(in, verdict.copy_bytes);
}

/// @brief read_struct for an entry where NULL means every default.
template <class T>
T read_struct_or_default(const T* in, const std::string& subject) {
  if (in == nullptr) return struct_extent_internal::defaults<T>();
  return read_struct(in, subject);
}

/// @brief Reads @p count caller-filled elements at the stride element 0's @c struct_size gives.
/// @details @p in is not read when @p count is 0.
/// @throws sonare::SonareParameterRefusal InvalidParameter "<subject>" for NULL with a nonzero
///         count or a span past the address space; element 0 as read_struct under
///         "<subject>[0]"; InvalidParameter "<subject>[i].struct_size" for a size differing
///         from element 0; NotSupported "<subject>[i].struct_size" for nonzero excess.
template <class T>
std::vector<T> read_struct_array(const T* in, size_t count, const std::string& subject) {
  namespace sx = struct_extent_internal;
  std::vector<T> out;
  if (count == 0) return out;
  if (in == nullptr) {
    throw sonare::SonareParameterRefusal::predicate(sonare::ErrorCode::InvalidParameter, subject,
                                                    sonare::util::refusal::kNonNullPredicate);
  }
  const sx::Verdict first = sx::judge<T>(in);
  if (first.code != SONARE_OK) sx::refuse_extent<T>(first, subject + "[0]");
  const size_t stride = first.size;
  if (count > std::numeric_limits<size_t>::max() / stride) {
    throw sonare::SonareParameterRefusal::predicate(
        sonare::ErrorCode::InvalidParameter, subject,
        "must span at most the address space: count times struct_size overflows");
  }
  out.reserve(count);
  out.push_back(sx::normalized<T>(in, first.copy_bytes));
  const auto* base = reinterpret_cast<const unsigned char*>(in);
  for (size_t i = 1; i < count; ++i) {
    const unsigned char* element = base + i * stride;
    const std::string element_subject = subject + "[" + std::to_string(i) + "]";
    if (sx::load_struct_size<T>(element) != stride) {
      throw sonare::SonareParameterRefusal::predicate(sonare::ErrorCode::InvalidParameter,
                                                      element_subject + ".struct_size",
                                                      "must equal " + subject + "[0].struct_size");
    }
    const sx::Verdict verdict = sx::judge<T>(element);
    if (verdict.code != SONARE_OK) sx::refuse_extent<T>(verdict, element_subject);
    out.push_back(sx::normalized<T>(element, verdict.copy_bytes));
  }
  return out;
}

/// @brief read_struct for a realtime entry: no throw, no allocation. @p out is written only on
///        SONARE_OK; NULL @p in is SONARE_ERROR_INVALID_PARAMETER.
template <class T>
SonareError try_read_struct(const T* in, T* out) noexcept {
  namespace sx = struct_extent_internal;
  if (in == nullptr) return SONARE_ERROR_INVALID_PARAMETER;
  const sx::Verdict verdict = sx::judge<T>(in);
  if (verdict.code != SONARE_OK) return verdict.code;
  *out = sx::normalized<T>(in, verdict.copy_bytes);
  return SONARE_OK;
}

/// @brief Accepts a struct embedded by value only at exactly sizeof(T); bytes past it belong to
///        the enclosing struct and are never read.
/// @throws sonare::SonareParameterRefusal InvalidParameter "<subject>.struct_size".
template <class T>
void check_nested_exact(const T& inner, const std::string& subject) {
  if (struct_extent_internal::load_struct_size<T>(&inner) == sizeof(T)) return;
  throw sonare::SonareParameterRefusal::predicate(
      sonare::ErrorCode::InvalidParameter, subject + ".struct_size",
      std::string("must be set by ") + StructTraits<T>::kInitName);
}

/// @brief Fills the first @p n bytes at @p p as an initialized T of @c struct_size @p n: the
///        defaults up to min(n, sizeof(T)), zero past them. @p n is a size the caller accepted.
template <class T>
void init_prefix(T* p, size_t n) noexcept {
  // Built in zeroed bytes and copied as bytes: a by-value copy need not carry zero padding.
  alignas(T) unsigned char full[sizeof(T)];
  std::memset(full, 0, sizeof full);
  StructTraits<T>::init_defaults(reinterpret_cast<T*>(full));
  std::memset(p, 0, n);
  std::memcpy(p, full, n < sizeof(T) ? n : sizeof(T));
  const uint32_t size = static_cast<uint32_t>(n);
  std::memcpy(reinterpret_cast<unsigned char*>(p) + offsetof(T, struct_size), &size, sizeof size);
}

/// @brief The verdict on a caller-sized output struct.
enum class OutStatus { kAccepted, kTooSmall, kOversize };

/// @brief Judges a non-NULL caller-sized output by its @c struct_size alone; the bytes past
///        sizeof(T) are the caller's and are not inspected.
template <class T>
OutStatus out_accept(const T* out) noexcept {
  const uint32_t n = struct_extent_internal::load_struct_size<T>(out);
  if (n < StructTraits<T>::kReleased[0]) return OutStatus::kTooSmall;
  if (n > kMaxStructSize) return OutStatus::kOversize;
  return OutStatus::kAccepted;
}

/// @brief Writes @p value into an out_accept-ed @p out, at most min(struct_size, sizeof(T))
///        bytes, leaving @p out's @c struct_size as the caller set it.
template <class T>
void write_struct_out(T* out, const T& value) noexcept {
  const uint32_t n = struct_extent_internal::load_struct_size<T>(out);
  std::memcpy(out, &value, n < sizeof(T) ? n : sizeof(T));
  std::memcpy(reinterpret_cast<unsigned char*>(out) + offsetof(T, struct_size), &n, sizeof n);
}

}  // namespace sonare_c_detail
