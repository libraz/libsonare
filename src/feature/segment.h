#pragma once

/// @file segment.h
/// @brief Low-level segmentation primitives matching librosa.segment.

#include <string>
#include <vector>

#include "util/parameter_checks.h"
#include "util/resource_limits.h"

namespace sonare {

/// @brief What the feature-row count of a recurrence matrix or agglomerative clustering accepts.
inline constexpr util::check::NumericDomain kSegmentFeatureRowsDomain =
    util::check::integer_domain_of<int>(0);

/// @brief What path_enhance's filter count accepts.
inline constexpr util::check::NumericDomain kPathEnhanceFilterCountDomain =
    util::check::integer_domain(1, resource::kMaxPathEnhanceFilters);

/// @brief Cross-similarity matrix between two feature matrices.
/// @details Mirrors `librosa.segment.cross_similarity`.
/// Computes pairwise distances between columns of `X` and `Y`, then produces
/// either raw similarity values (mode "connectivity") or a Gaussian-kernel
/// affinity matrix (mode "affinity").
/// @param X Features [X_rows x X_cols] row-major (X_cols samples, X_rows feature dim).
/// @param X_rows Feature dimension.
/// @param X_cols Number of samples in X.
/// @param Y Features [Y_rows x Y_cols] row-major.
/// @param Y_rows Must equal `X_rows`.
/// @param Y_cols Number of samples in Y.
/// @param k When > 0, keep the k nearest neighbours per X-column; otherwise
///          return the dense similarity matrix (mode="connectivity") or use
///          `k = 2 * ceil(sqrt(Y_cols))` for bandwidth estimation
///          (mode="affinity").
/// @param metric "cosine" or "euclidean"; any other token is refused (InvalidParameter).
/// @param mode "connectivity" returns raw similarity (cosine) or negative
///             distance (euclidean) values, top-k trimmed when `k > 0`.
///             "affinity" returns librosa's `exp(-d / bandwidth)` affinity
///             matrix where bandwidth is the median k-th-nearest-neighbour
///             distance, transposed to [Y_cols x X_cols]. Self-pairs are
///             excluded from the neighbour set when X and Y alias.
/// @return Row-major matrix. Shape is [X_cols x Y_cols] for connectivity mode
///         and [Y_cols x X_cols] for affinity mode (matching librosa).
/// @throw sonare::SonareException (InvalidParameter) naming @p X_cols when the similarity
///        matrix would pass resource::kMaxOfflineAudioSamples elements.
std::vector<float> cross_similarity(const float* X, int X_rows, int X_cols, const float* Y,
                                    int Y_rows, int Y_cols, int k = 0,
                                    const std::string& metric = "cosine",
                                    const std::string& mode = "connectivity");

/// @brief Self-similarity (recurrence) matrix.
/// @details Wraps @ref cross_similarity with `X == Y`. When `sym=true` the
/// returned matrix is symmetrised. `width` excludes the |i - j| < width band
/// from neighbours (matches librosa). Mode "affinity" applies librosa's
/// Gaussian kernel `exp(-d / bandwidth)`. @p metric is "cosine" or "euclidean", and a @p cols
/// whose cols x cols matrix would pass resource::kMaxOfflineAudioSamples elements is refused.
std::vector<float> recurrence_matrix(const float* data, int rows, int cols, int k = 0,
                                     int width = 1, bool sym = false,
                                     const std::string& metric = "euclidean",
                                     const std::string& mode = "connectivity");

/// @brief Converts a recurrence matrix to a lag matrix (librosa.segment.recurrence_to_lag,
///        axis=-1).
/// @details Lag-by-time: `lag[l, i] = rec[(i + l) mod n_lags, i]`, the recurrence first
///          zero-padded to 2n rows when @p pad. Padded, rows 0..n-1 hold lags 0..n-1 and row
///          2n - k holds lag -k; unpadded, the lags wrap modulo n.
/// @param rec Recurrence matrix [n x n] row-major.
/// @param n Matrix dimension.
/// @param pad Pad with zeros so positive and negative lags stay apart (librosa default).
/// @return Row-major lag matrix [2n x n] when @p pad, else [n x n].
std::vector<float> recurrence_to_lag(const float* rec, int n, bool pad = true);

/// @brief Inverse of @ref recurrence_to_lag (librosa.segment.lag_to_recurrence).
/// @param lag Lag matrix [n_lags x n_rows] row-major.
/// @param n_lags n_rows for the unpadded (wrapped) layout, 2 * n_rows for the padded one.
/// @throw sonare::SonareException (InvalidParameter) for any other @p n_lags.
std::vector<float> lag_to_recurrence(const float* lag, int n_rows, int n_lags);

/// @brief Subdivides each segment between consecutive boundary frames into at
///        most @p n_segments smaller chunks by clustering its column features.
/// @details Mirrors librosa.segment.subsegment. The parent boundaries are
///          normalized first (clamped into [0, cols], the 0 and cols endpoints
///          added, duplicates dropped), then each parent span [a, b) is cut into
///          exactly `min(n_segments, b - a)` runs under a time-contiguity
///          constraint, so every emitted boundary opens a contiguous stretch of
///          frames and no parent span can contribute more than @p n_segments
///          boundaries.
/// @param data Feature matrix [rows x cols] row-major.
/// @param rows Feature dimension.
/// @param cols Number of frames.
/// @param boundaries Parent boundary frames.
/// @param n_segments Maximum sub-segments per parent span.
/// @return Sorted, de-duplicated vector of refined boundary indices, always
///         starting at 0 and ending at @p cols.
std::vector<int> subsegment(const float* data, int rows, int cols,
                            const std::vector<int>& boundaries, int n_segments = 4);

/// @brief Agglomerative clustering of the columns of @p data into @p k groups.
/// @details Supports linkages "average" (default), "single", "complete", and
///          "ward" via Lance-Williams updates. Distances are squared euclidean
///          (required for Ward; equivalent up to monotone transform for the
///          others).
/// @return A length-`cols` vector of cluster labels in [0, k).
std::vector<int> agglomerative(const float* data, int rows, int cols, int k,
                               const std::string& linkage = "average");

/// @brief Enhances diagonals in a recurrence matrix via Gaussian smoothing
///        along the diagonal direction.
/// @details The result is the cellwise maximum over @p n_filters sheared diagonal filters; a
///          non-finite cell is carried, and a cell any filter reads NaN from is NaN.
/// @return Row-major [n x n] enhanced matrix.
/// @throw sonare::SonareException (InvalidParameter) for a @p win above `2 * n - 1`, past
///        which a tap can no longer land inside the matrix, an @p n whose `n * n` matrix passes
///        resource::kMaxOfflineAudioSamples, or an @p n_filters outside
///        @ref kPathEnhanceFilterCountDomain.
std::vector<float> path_enhance(const float* rec, int n, int win, int max_ratio = 2,
                                int min_ratio = 0, int n_filters = 7);

}  // namespace sonare
