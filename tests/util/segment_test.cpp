/// @file segment_test.cpp
/// @brief Unit tests for feature/segment primitives.

#include "feature/segment.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "util/exception.h"
#include "util/resource_limits.h"

using namespace sonare;

namespace {
std::vector<float> identity_features(int rows, int cols) {
  // rows features, cols samples. Set bit r in sample (r % cols) to 1.
  std::vector<float> X(static_cast<size_t>(rows) * cols, 0.0f);
  for (int r = 0; r < rows && r < cols; ++r) X[r * cols + r] = 1.0f;
  return X;
}
}  // namespace

TEST_CASE("cross_similarity self-cosine has diagonal of 1", "[util][segment]") {
  auto X = identity_features(3, 3);
  auto S = cross_similarity(X.data(), 3, 3, X.data(), 3, 3, 0, "cosine");
  REQUIRE(S.size() == 9);
  for (int i = 0; i < 3; ++i) {
    REQUIRE(S[i * 3 + i] > 0.9f);
  }
}

TEST_CASE("recurrence_matrix excludes central diagonal band", "[util][segment]") {
  auto X = identity_features(3, 3);
  auto R = recurrence_matrix(X.data(), 3, 3, 0, /*width=*/1, false, "cosine");
  REQUIRE(R.size() == 9);
  for (int i = 0; i < 3; ++i) {
    REQUIRE(R[i * 3 + i] == 0.0f);
  }
}

TEST_CASE("recurrence_to_lag / lag_to_recurrence shapes", "[util][segment]") {
  std::vector<float> R{
      1.0f, 0.5f, 0.0f, 0.0f, 1.0f, 0.5f, 0.5f, 0.0f, 1.0f,
  };
  auto lag = recurrence_to_lag(R.data(), 3, false);
  REQUIRE(lag.size() == 9);
  auto roundtrip = lag_to_recurrence(lag.data(), 3, 3);
  REQUIRE(roundtrip.size() == 9);
  // The default pads, as librosa does: 2n lag rows by n frames.
  REQUIRE(recurrence_to_lag(R.data(), 3).size() == 18);
}

TEST_CASE("subsegment refines boundaries", "[util][segment]") {
  std::vector<float> X(10, 0.0f);
  std::vector<int> bounds{0, 10};
  auto out = subsegment(X.data(), 1, 10, bounds, 4);
  REQUIRE(out.size() >= bounds.size());
}

TEST_CASE("subsegment splits on feature content not fixed width", "[util][segment]") {
  // Two clips with identical parent boundaries but different content must yield
  // different interior boundaries placed at the content transition — clustering
  // splits where the feature vectors change. (Previously subsegment ignored the
  // data and always emitted fixed equal-width chunks, identical for both.)
  const std::vector<int> bounds{0, 8};

  std::vector<float> mid_change{0.0f, 0.0f, 0.0f, 0.0f, 5.0f, 5.0f, 5.0f, 5.0f};
  auto a = subsegment(mid_change.data(), 1, 8, bounds, 2);
  REQUIRE(std::find(a.begin(), a.end(), 4) != a.end());

  std::vector<float> early_change{0.0f, 0.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f};
  auto b = subsegment(early_change.data(), 1, 8, bounds, 2);
  REQUIRE(std::find(b.begin(), b.end(), 2) != b.end());

  // Content-driven: the split positions differ for the two clips.
  REQUIRE(a != b);
}

TEST_CASE("agglomerative returns valid label range", "[util][segment]") {
  auto X = identity_features(4, 6);
  auto labels = agglomerative(X.data(), 4, 6, 2);
  REQUIRE(labels.size() == 6);
  int max_label = 0;
  for (int l : labels) max_label = std::max(max_label, l);
  REQUIRE(max_label < 2);
}

TEST_CASE("path_enhance preserves shape", "[util][segment]") {
  std::vector<float> R(9, 1.0f);
  auto enhanced = path_enhance(R.data(), 3, 3);
  REQUIRE(enhanced.size() == 9);
}

TEST_CASE("segment matrix builders reject overflowing dimensions", "[util][segment]") {
  // cross_similarity / recurrence_matrix index their output with int expressions
  // (`i * cols + j`); a column count whose squared element count passes the offline
  // sample cap is rejected before allocation or any pointer read, so the dummy pointer
  // is never dereferenced.
  float dummy = 0.0f;
  REQUIRE_THROWS_AS(
      cross_similarity(&dummy, 1, 50000, &dummy, 1, 50000, 0, "cosine", "connectivity"),
      SonareException);
  REQUIRE_THROWS_AS(recurrence_matrix(&dummy, 1, 50000, 0, 1, false, "cosine", "connectivity"),
                    SonareException);
  REQUIRE_THROWS_AS(recurrence_to_lag(&dummy, 50000, true), SonareException);
}

TEST_CASE("subsegment emits at most n_segments boundaries per parent span",
          "[util][segment][subsegment]") {
  // librosa cuts each parent span into exactly min(n_segments, len) runs. Under
  // unconstrained clustering a label can recur after an interruption, so the
  // count of label transitions -- and therefore the emitted boundary count --
  // is unbounded by n_segments. This feature pattern alternates between two
  // values, which is precisely the case that produces a transition at nearly
  // every column when contiguity is not enforced.
  const int cols = 24;
  const int rows = 1;
  std::vector<float> alternating(static_cast<size_t>(cols));
  for (int c = 0; c < cols; ++c) {
    alternating[static_cast<size_t>(c)] = (c % 2 == 0) ? 0.0f : 5.0f;
  }

  const std::vector<int> parents{0, 12, cols};
  const int n_segments = 3;
  const auto out = subsegment(alternating.data(), rows, cols, parents, n_segments);

  // Endpoints plus at most (n_segments - 1) interior cuts per parent span.
  REQUIRE(out.front() == 0);
  REQUIRE(out.back() == cols);
  REQUIRE(std::is_sorted(out.begin(), out.end()));
  REQUIRE(std::adjacent_find(out.begin(), out.end()) == out.end());

  for (size_t p = 0; p + 1 < parents.size(); ++p) {
    const int a = parents[p];
    const int b = parents[p + 1];
    const auto in_span =
        std::count_if(out.begin(), out.end(), [&](int f) { return f >= a && f < b; });
    CAPTURE(a, b, in_span, n_segments, out.size());
    REQUIRE(in_span <= n_segments);
    REQUIRE(in_span >= 1);  // the parent boundary itself is always retained
  }
}

TEST_CASE("subsegment splits at the true plateau edges", "[util][segment][subsegment]") {
  // Three plateaus of unequal width inside one parent span: the contiguous Ward
  // merge must recover exactly their edges rather than equal-width thirds.
  // (This pins split placement. The bound on how MANY boundaries a span may
  // emit is the separate case above -- an unconstrained clustering passes this
  // one, because these plateaus happen to cluster contiguously anyway.)
  const int cols = 12;
  std::vector<float> plateaus{0.0f, 0.0f, 0.0f, 9.0f, 9.0f, 9.0f,
                              9.0f, 9.0f, 0.5f, 0.5f, 0.5f, 0.5f};
  REQUIRE(plateaus.size() == static_cast<size_t>(cols));

  const std::vector<int> parents{0, cols};
  const auto out = subsegment(plateaus.data(), 1, cols, parents, 3);

  // Exactly the two interior plateau edges, plus the two endpoints.
  const std::vector<int> expected{0, 3, 8, cols};
  CAPTURE(out.size());
  REQUIRE(out == expected);
}

TEST_CASE("top-k trimming zeroes every position outside a row's own top k",
          "[util][segment][topk]") {
  // Both trims write their kept values into one scratch row before copying it back. A
  // position outside this row's top k must read 0 rather than whatever the previous row
  // kept there, so the scratch has to start from zeros on every row -- which is what a
  // per-row vector used to provide. The features are one-dimensional integers, so
  // -euclidean similarity is exact and the expected matrix can be written out in full.
  SECTION("cross_similarity") {
    const std::vector<float> X{0.0f, 10.0f};
    const std::vector<float> Y{1.0f, 2.0f, 10.0f, 11.0f};
    const auto S = cross_similarity(X.data(), 1, 2, Y.data(), 1, 4, /*k=*/2, "euclidean");
    REQUIRE(S.size() == 8);

    // Row 0 keeps columns 0 and 1; row 1 keeps columns 2 and 3. Carrying row 0's scratch
    // into row 1 would leave -1 and -2 in row 1's first two columns.
    const std::vector<float> expected{-1.0f, -2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f};
    for (size_t i = 0; i < expected.size(); ++i) {
      CAPTURE(i);
      REQUIRE(S[i] == expected[i]);
    }
  }

  SECTION("recurrence_matrix") {
    const std::vector<float> D{0.0f, 1.0f, 10.0f, 11.0f};
    const auto R =
        recurrence_matrix(D.data(), 1, 4, /*k=*/2, /*width=*/1, /*sym=*/false, "euclidean");
    REQUIRE(R.size() == 16);

    // Each row keeps its two nearest neighbours outside the diagonal band, which is
    // never a candidate. Rows 2 and 3 are the ones a carried-over scratch would
    // corrupt, in column 0, which rows 0 and 1 kept and they do not.
    const std::vector<float> expected{0.0f, -1.0f, -10.0f, 0.0f,  -1.0f, 0.0f,   -9.0f, 0.0f,
                                      0.0f, -9.0f, 0.0f,   -1.0f, 0.0f,  -10.0f, -1.0f, 0.0f};
    for (size_t i = 0; i < expected.size(); ++i) {
      CAPTURE(i);
      REQUIRE(R[i] == expected[i]);
    }
  }
}

TEST_CASE("the segment primitives refuse features they cannot order", "[util][segment][numeric]") {
  // 64 columns, because the neighbour selection has to leave the small-input
  // paths that answer a mixed range the same way with or without the guard.
  const int rows = 4;
  const int cols = 64;
  std::vector<float> clean(static_cast<size_t>(rows) * cols);
  uint32_t state = 0xc0ffeeu;
  for (auto& v : clean) {
    state = state * 1664525u + 1013904223u;
    v = static_cast<float>(state >> 8) / static_cast<float>(1u << 24);
  }
  std::vector<float> poisoned = clean;
  poisoned[30] = std::numeric_limits<float>::quiet_NaN();

  // One cell used to leave as 16 non-finite affinity cells and 126 connectivity
  // cells, and the k-th-neighbour sort ran over a range with no ordering at all.
  CHECK_THROWS_AS(recurrence_matrix(poisoned.data(), rows, cols, 0, 1, false, "cosine", "affinity"),
                  SonareException);
  CHECK_THROWS_AS(
      recurrence_matrix(poisoned.data(), rows, cols, 0, 1, false, "euclidean", "connectivity"),
      SonareException);
  CHECK_THROWS_AS(cross_similarity(poisoned.data(), rows, cols, poisoned.data(), rows, cols, 0,
                                   "cosine", "affinity"),
                  SonareException);
  CHECK_THROWS_AS(subsegment(poisoned.data(), rows, cols, {0, 32, 64}, 4), SonareException);
  CHECK_THROWS_AS(agglomerative(poisoned.data(), rows, cols, 4, "average"), SonareException);

  // The same four calls on the same matrix with that one cell finite. Without
  // this the case would pass just as well for a guard that refused everything.
  const auto affinity =
      recurrence_matrix(clean.data(), rows, cols, 0, 1, false, "cosine", "affinity");
  REQUIRE(affinity.size() == static_cast<size_t>(cols) * cols);
  for (float v : affinity) REQUIRE(std::isfinite(v));
  REQUIRE_NOTHROW(cross_similarity(clean.data(), rows, cols, clean.data(), rows, cols, 0, "cosine",
                                   "affinity"));
  REQUIRE_NOTHROW(subsegment(clean.data(), rows, cols, {0, 32, 64}, 4));
  REQUIRE_NOTHROW(agglomerative(clean.data(), rows, cols, 4, "average"));

  SECTION("a matrix the caller already computed is carried rather than refused") {
    // These three reshape or filter a similarity matrix instead of deriving
    // distances from features, so they have no ordering to protect and no
    // opinion about the values they were handed. The split is deliberate.
    const int n = 16;
    std::vector<float> rec(static_cast<size_t>(n) * n, 0.25f);
    rec[static_cast<size_t>(7 * n + 11)] = std::numeric_limits<float>::quiet_NaN();

    const auto lag = recurrence_to_lag(rec.data(), n, false);
    const auto back = lag_to_recurrence(rec.data(), n, n);
    const auto enhanced = path_enhance(rec.data(), n, 3, 2, 1, 7);
    const auto count_bad = [](const std::vector<float>& v) {
      return std::count_if(v.begin(), v.end(), [](float x) { return !std::isfinite(x); });
    };
    // A reshape moves the one cell; the filter spreads it over its own support.
    CHECK(count_bad(lag) == 1);
    CHECK(count_bad(back) == 1);
    CHECK(count_bad(enhanced) > 0);
  }
}

TEST_CASE("lag_to_recurrence inverts recurrence_to_lag with and without padding",
          "[util][segment]") {
  for (const int n : {1, 4, 7}) {
    std::vector<float> rec(static_cast<size_t>(n) * n);
    for (size_t i = 0; i < rec.size(); ++i) rec[i] = static_cast<float>(i + 1);
    for (const bool pad : {false, true}) {
      INFO("n " << n << " pad " << pad);
      const auto lag = recurrence_to_lag(rec.data(), n, pad);
      const int n_lags = pad ? 2 * n : n;
      REQUIRE(lag.size() == static_cast<size_t>(n) * n_lags);
      REQUIRE(lag_to_recurrence(lag.data(), n, n_lags) == rec);
    }
  }
  // A lag height that is neither n nor 2n names no layout, 2n - 1 included.
  const std::vector<float> lag(4 * 7, 1.0f);
  REQUIRE_THROWS_AS(lag_to_recurrence(lag.data(), 4, 7), SonareException);
  REQUIRE_THROWS_AS(lag_to_recurrence(lag.data(), 4, 5), SonareException);
}

namespace {

template <typename Fn>
bool refused_naming(Fn&& fn, const std::string& expected) {
  try {
    fn();
  } catch (const SonareException& error) {
    return error.code() == ErrorCode::InvalidParameter &&
           std::string(error.what()).find(expected) != std::string::npos;
  }
  return false;
}

}  // namespace

TEST_CASE("segment similarity refuses a metric it does not compute", "[util][segment]") {
  const auto X = identity_features(3, 4);
  const std::string refusal = "metric must be one of cosine, euclidean";
  for (const char* mode : {"connectivity", "affinity"}) {
    INFO("mode " << mode);
    CHECK(refused_naming(
        [&] { cross_similarity(X.data(), 3, 4, X.data(), 3, 4, 0, "manhattan", mode); }, refusal));
    CHECK(refused_naming([&] { recurrence_matrix(X.data(), 3, 4, 0, 1, false, "manhattan", mode); },
                         refusal));
    // The token is checked before the extents: an empty matrix is refused all the same.
    CHECK(refused_naming(
        [&] { cross_similarity(X.data(), 3, 0, X.data(), 3, 0, 0, "Cosine", mode); }, refusal));
    for (const char* metric : {"cosine", "euclidean"}) {
      CHECK(cross_similarity(X.data(), 3, 4, X.data(), 3, 4, 0, metric, mode).size() == 16);
      CHECK(recurrence_matrix(X.data(), 3, 4, 0, 1, false, metric, mode).size() == 16);
    }
  }
}

TEST_CASE("segment similarity matrices are bounded by the int index range", "[util][segment]") {
  // 46341^2 and 32768 x 65536 pass INT_MAX, so each is refused before any read of the dummy.
  float dummy = 0.0f;
  const std::string refusal = "within 2147483647 elements";
  CHECK(refused_naming(
      [&] { cross_similarity(&dummy, 1, 46341, &dummy, 1, 46341, 0, "cosine", "connectivity"); },
      "x_cols must keep the similarity matrix " + refusal));
  CHECK(refused_naming(
      [&] { recurrence_matrix(&dummy, 1, 46341, 0, 1, false, "cosine", "affinity"); },
      "cols must keep the recurrence matrix " + refusal));
  CHECK(refused_naming([&] { recurrence_to_lag(&dummy, 32768, true); },
                       "n must keep the lag matrix " + refusal));
}

TEST_CASE("path_enhance takes the window as given", "[util][segment]") {
  const std::vector<float> one{1.0f};
  CHECK(path_enhance(one.data(), 1, 1).size() == 1);
  CHECK(path_enhance(one.data(), 1, 2).size() == 1);
  const std::vector<float> rec(9, 1.0f);
  CHECK(path_enhance(rec.data(), 3, 5).size() == 9);
  CHECK(path_enhance(rec.data(), 3, 6).size() == 9);
  CHECK(path_enhance(rec.data(), 3, 101).size() == 9);
  // Only the resource ceiling bounds the window, so no multi-gigabyte kernel is allocated.
  CHECK(refused_naming([&] { path_enhance(rec.data(), 3, std::numeric_limits<int>::max()); },
                       "win must be at most 500000000"));
  // The filter count is bounded by the distinct kernels a window can rasterise, not by n.
  const std::vector<float> rec16(256, 0.5f);
  CHECK(path_enhance(rec16.data(), 16, 3, 2, 0, resource::kMaxPathEnhanceFilters).size() == 256);
  for (int n_filters : {resource::kMaxPathEnhanceFilters + 1, std::numeric_limits<int>::max()}) {
    CAPTURE(n_filters);
    CHECK(refused_naming([&] { path_enhance(rec16.data(), 16, 3, 2, 0, n_filters); },
                         "n_filters must be an integer in [1, 1024]"));
  }
}

TEST_CASE("path_enhance keeps a NaN whichever filter reads it", "[util][segment][numeric]") {
  // At (8, 12) the half-slope filter, first of seven, reads only finite cells while the main
  // diagonal reads the NaN at (7, 11); the fold must not let the first answer stand.
  const int n = 16;
  std::vector<float> rec(static_cast<size_t>(n) * n, 0.25f);
  rec[static_cast<size_t>(7 * n + 11)] = std::numeric_limits<float>::quiet_NaN();
  const auto diagonal = path_enhance(rec.data(), n, 3, 2, 0, 1);
  const auto fanned = path_enhance(rec.data(), n, 3, 2, 0, 7);
  REQUIRE(std::isnan(diagonal[static_cast<size_t>(8 * n + 12)]));
  for (size_t idx = 0; idx < diagonal.size(); ++idx) {
    INFO("cell " << idx);
    if (std::isnan(diagonal[idx])) CHECK(std::isnan(fanned[idx]));
  }
}
