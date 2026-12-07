#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "automation/automation_engine.h"
#include "automation/parameter.h"
#include "mixing/automation_lane.h"
#include "util/automation_curve.h"
#include "util/exception.h"

using Catch::Matchers::WithinAbs;

namespace {

class CaptureProcessor final : public sonare::rt::ProcessorBase {
 public:
  void prepare(double, int) override {}
  void process(float* const*, int, int) override {}
  void reset() override {}

  bool set_parameter_impl(unsigned int param_id, float value) override {
    last_param = param_id;
    last_value = value;
    ++set_count;
    return true;
  }

  bool parameter_is_realtime_safe(unsigned int param_id) const noexcept override {
    return param_id != 99;
  }

  unsigned int last_param = 0;
  float last_value = 0.0f;
  int set_count = 0;
};

// Counts parameter writes per id from any thread. When `hold` is set, the
// first write signals `entered` and then waits for `release`, parking the
// calling apply() mid-lane-loop with its target table pinned.
class HandshakeProcessor final : public sonare::rt::ProcessorBase {
 public:
  explicit HandshakeProcessor(uint32_t owned_id) : owned_id_(owned_id) {}

  void prepare(double, int) override {}
  void process(float* const*, int, int) override {}
  void reset() override {}

  bool set_parameter_impl(unsigned int param_id, float) override {
    if (param_id == owned_id_) {
      owned_writes.fetch_add(1, std::memory_order_relaxed);
    } else {
      foreign_writes.fetch_add(1, std::memory_order_relaxed);
    }
    if (hold.exchange(false, std::memory_order_acq_rel)) {
      entered.store(true, std::memory_order_release);
      while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
    }
    return true;
  }

  std::atomic<int> owned_writes{0};
  std::atomic<int> foreign_writes{0};
  std::atomic<bool> hold{false};
  std::atomic<bool> entered{false};
  std::atomic<bool> release{false};

 private:
  uint32_t owned_id_;
};

// Captures AutomationEngine::EngineParamRouter callbacks (engine-reserved
// parameter namespace) and returns a configurable accept/reject result.
struct RouterCapture {
  uint32_t last_param = 0;
  float last_value = 0.0f;
  int call_count = 0;
  bool accept = true;

  static bool route(void* context, uint32_t param_id, float value) {
    auto* self = static_cast<RouterCapture*>(context);
    self->last_param = param_id;
    self->last_value = value;
    ++self->call_count;
    return self->accept;
  }
};

constexpr uint32_t kEngineNamespaceMask = 0xFFFF0000u;
constexpr uint32_t kEngineNamespaceMatch = 0x4D580000u;

// Captures AutomationEngine::LaneReleaseCallback invocations (see
// set_lane_release_callback).
struct ReleaseCapture {
  std::vector<uint32_t> released;

  static void release(void* context, uint32_t param_id) {
    static_cast<ReleaseCapture*>(context)->released.push_back(param_id);
  }
};

}  // namespace

TEST_CASE("AutomationLane evaluates hold linear exponential and s-curve breakpoints",
          "[automation]") {
  sonare::automation::AutomationLane hold(1);
  hold.set_points({{0.0, 0.25f, sonare::automation::CurveType::Hold},
                   {1.0, 0.75f, sonare::automation::CurveType::Linear}});
  REQUIRE_THAT(hold.value_at(0.5), WithinAbs(0.25f, 1.0e-6f));

  sonare::automation::AutomationLane linear(2);
  linear.set_points({{0.0, 0.0f, sonare::automation::CurveType::Linear},
                     {1.0, 1.0f, sonare::automation::CurveType::Linear}});
  REQUIRE_THAT(linear.value_at(0.25), WithinAbs(0.25f, 1.0e-6f));

  sonare::automation::AutomationLane exponential(3);
  exponential.set_points({{0.0, 1.0f, sonare::automation::CurveType::Exponential},
                          {1.0, 4.0f, sonare::automation::CurveType::Linear}});
  REQUIRE_THAT(exponential.value_at(0.5), WithinAbs(2.0f, 1.0e-5f));

  sonare::automation::AutomationLane s_curve(4);
  s_curve.set_points({{0.0, 0.0f, sonare::automation::CurveType::SCurve},
                      {1.0, 1.0f, sonare::automation::CurveType::Linear}});
  REQUIRE_THAT(s_curve.value_at(0.5), WithinAbs(0.5f, 1.0e-6f));
  REQUIRE(s_curve.next_breakpoint_after(0.25) == 1.0);
}

TEST_CASE("AutomationLane set_points keeps the first of duplicate-ppq points deterministically",
          "[automation]") {
  // Documented contract: duplicates at the same ppq collapse to the FIRST
  // occurrence in the supplied list (stable sort), independent of how the
  // surrounding points are ordered.
  sonare::automation::AutomationLane lane(1);
  lane.set_points({{2.0, 0.9f, sonare::automation::CurveType::Linear},
                   {1.0, 0.25f, sonare::automation::CurveType::Linear},
                   {1.0, 0.75f, sonare::automation::CurveType::Linear},
                   {0.0, 0.1f, sonare::automation::CurveType::Linear}});
  REQUIRE(lane.points().size() == 3);
  REQUIRE_THAT(lane.value_at(1.0), WithinAbs(0.25f, 1.0e-6f));
}

TEST_CASE("AutomationLane rejects invalid breakpoints without replacing its points",
          "[automation][numeric]") {
  sonare::automation::AutomationLane lane(1);
  const std::vector<sonare::automation::Breakpoint> original{
      {0.0, 0.25f, sonare::automation::CurveType::Hold},
      {1.0, 0.75f, sonare::automation::CurveType::Linear}};
  lane.set_points(original);

  REQUIRE_THROWS_AS(lane.set_points({{std::numeric_limits<double>::quiet_NaN(), 0.5f,
                                      sonare::automation::CurveType::Linear}}),
                    sonare::SonareException);
  REQUIRE(lane.points() == original);

  REQUIRE_THROWS_AS(lane.set_points({{0.0, std::numeric_limits<float>::infinity(),
                                      sonare::automation::CurveType::Linear}}),
                    sonare::SonareException);
  REQUIRE(lane.points() == original);
}

TEST_CASE("Engine and mixer automation lanes share identical curve shapes", "[automation]") {
  // Regression: the mixer lane previously fell back to linear for any segment
  // whose endpoints were not both strictly positive, while the engine lane used
  // a signed-log domain. Both now route through interpolate_curve(), so a
  // negative-endpoint Exponential segment must produce the same shape on both.
  using sonare::AutomationCurve;
  using sonare::interpolate_curve;

  // Negative dB-domain endpoints, midpoint of an Exponential segment.
  const double engine_mid = interpolate_curve(AutomationCurve::Exponential, -1.0, -4.0, 0.5);
  REQUIRE(engine_mid < 0.0);  // stays negative, not linearised through 0
  REQUIRE_THAT(engine_mid, WithinAbs(-2.0, 1.0e-5));

  sonare::mixing::AutomationEvent a{};
  a.value = -1.0f;
  a.sample_pos = 0;
  a.curve = AutomationCurve::Exponential;
  sonare::mixing::AutomationEvent b{};
  b.value = -4.0f;
  b.sample_pos = 100;
  const float mixer_mid = sonare::mixing::interpolate_automation_value(a, b, 50.0);
  REQUIRE_THAT(static_cast<double>(mixer_mid), WithinAbs(engine_mid, 1.0e-5));
}

TEST_CASE("AutomationEngine applies lane values through ProcessorBase set_parameter",
          "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);

  sonare::automation::AutomationLane lane(7);
  lane.set_points({{0.0, 0.0f, sonare::automation::CurveType::Linear},
                   {1.0, 1.0f, sonare::automation::CurveType::Linear}});

  CaptureProcessor processor;
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_lanes({lane});
  engine.acquire_lanes();
  engine.bind_target(7, &processor);

  sonare::transport::TransportState state{};
  state.sample_position = 0;
  engine.apply(state, 12000, 64);

  REQUIRE(processor.last_param == 7);
  REQUIRE(processor.set_count == 1);
  REQUIRE_THAT(processor.last_value, WithinAbs(0.5f, 1.0e-6f));
}

TEST_CASE("AutomationEngine keeps the first lane for a duplicate target", "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);
  sonare::automation::AutomationLane first(7);
  first.set_points({{0.0, 0.25f, sonare::automation::CurveType::Linear}});
  sonare::automation::AutomationLane second(7);
  second.set_points({{0.0, 0.75f, sonare::automation::CurveType::Linear}});
  CaptureProcessor processor;
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_lanes({first, second});
  REQUIRE(engine.lane_count() == 1);
  engine.acquire_lanes();
  REQUIRE(engine.bind_target(7, &processor));
  engine.apply({}, 0, 64);
  REQUIRE(processor.set_count == 1);
  REQUIRE_THAT(processor.last_value, WithinAbs(0.25f, 1.0e-6f));
}

TEST_CASE("AutomationEngine skips non realtime-safe parameters", "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);

  sonare::automation::AutomationLane lane(99);
  lane.set_points({{0.0, 0.1f, sonare::automation::CurveType::Linear}});

  CaptureProcessor processor;
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_lanes({lane});
  engine.acquire_lanes();
  engine.bind_target(99, &processor);

  sonare::transport::TransportState state{};
  engine.apply(state, 0, 64);

  REQUIRE(processor.set_count == 0);
}

TEST_CASE("AutomationEngine rejects registered non realtime-safe parameters before processor",
          "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);

  sonare::automation::AutomationLane lane(7);
  lane.set_points({{0.0, 0.25f, sonare::automation::CurveType::Linear}});

  CaptureProcessor processor;
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_parameter_metadata(
      {{7, "mode", "", 0.0f, 1.0f, 0.0f, false, sonare::automation::CurveType::Linear}});
  engine.set_lanes({lane});
  engine.acquire_lanes();
  REQUIRE(engine.bind_target(7, &processor));

  sonare::transport::TransportState state{};
  engine.apply(state, 0, 64);

  REQUIRE(processor.set_count == 0);
  REQUIRE(engine.non_realtime_safe_rejection_count() == 1);
  REQUIRE(engine.unknown_target_count() == 0);

  REQUIRE_FALSE(engine.set_parameter(7, 0.75f));
  REQUIRE(processor.set_count == 0);
  REQUIRE(engine.non_realtime_safe_rejection_count() == 2);
  REQUIRE(engine.unknown_target_count() == 0);
}

TEST_CASE("AutomationEngine reports target binding table overflow", "[automation]") {
  sonare::automation::AutomationEngine engine;
  std::vector<CaptureProcessor> processors(129);

  for (uint32_t id = 1; id <= 128; ++id) {
    REQUIRE(engine.bind_target(id, &processors[id - 1]));
  }
  REQUIRE_FALSE(engine.bind_target(129, &processors.back()));
  REQUIRE(engine.bind_target_overflow_count() == 1);
  REQUIRE_FALSE(engine.bind_target(0, &processors.front()));
  REQUIRE_FALSE(engine.bind_target(130, nullptr));
}

TEST_CASE("AutomationEngine reports apply before lane acquisition", "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);

  sonare::automation::AutomationLane lane(7);
  lane.set_points({{0.0, 0.25f, sonare::automation::CurveType::Linear}});

  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_lanes({lane});

  sonare::transport::TransportState state{};
  engine.apply(state, 0, 64);

  REQUIRE(engine.stale_lane_apply_count() == 1);
  engine.acquire_lanes();
  engine.apply(state, 0, 64);
  REQUIRE(engine.stale_lane_apply_count() == 1);
}

TEST_CASE("AutomationEngine collects breakpoint boundaries", "[automation]") {
  sonare::automation::AutomationLane first(1);
  first.set_points({{0.0, 0.0f, sonare::automation::CurveType::Linear},
                    {1.0, 1.0f, sonare::automation::CurveType::Linear},
                    {2.0, 0.0f, sonare::automation::CurveType::Linear}});
  sonare::automation::AutomationLane second(2);
  second.set_points({{0.5, 0.0f, sonare::automation::CurveType::Linear},
                     {1.0, 0.5f, sonare::automation::CurveType::Linear}});

  sonare::automation::AutomationEngine engine;
  engine.set_lanes({first, second});
  engine.acquire_lanes();

  sonare::automation::AutomationBoundaryList boundaries;
  engine.collect_boundaries(0.25, 2.0, &boundaries);

  REQUIRE(boundaries.size == 3);
  REQUIRE(boundaries.ppq[0] == 0.5);
  REQUIRE(boundaries.ppq[1] == 1.0);
  REQUIRE(boundaries.ppq[2] == 2.0);
  REQUIRE_FALSE(boundaries.overflowed);
}

TEST_CASE("Automation boundaries do not spend capacity on duplicate PPQ values",
          "[automation][regression]") {
  sonare::automation::AutomationBoundaryList boundaries;
  constexpr double kShared = 1.25;
  constexpr double kLater = 2.5;

  for (size_t i = 0; i < sonare::automation::AutomationBoundaryList::kCapacity; ++i) {
    REQUIRE(boundaries.add(kShared));
  }
  REQUIRE(boundaries.add(kLater));
  REQUIRE(boundaries.size == 2);
  REQUIRE_FALSE(boundaries.overflowed);
  boundaries.sort_unique();
  REQUIRE(boundaries.size == 2);
  REQUIRE(boundaries.ppq[0] == kShared);
  REQUIRE(boundaries.ppq[1] == kLater);

  // Reversing lane order preserves the same unique set; a 65th distinct value overflows.
  sonare::automation::AutomationBoundaryList reversed;
  REQUIRE(reversed.add(kLater));
  for (size_t i = 0; i < sonare::automation::AutomationBoundaryList::kCapacity; ++i) {
    REQUIRE(reversed.add(kShared));
  }
  REQUIRE(reversed.size == 2);
  REQUIRE_FALSE(reversed.overflowed);
  reversed.sort_unique();
  REQUIRE(reversed.ppq[0] == kShared);
  REQUIRE(reversed.ppq[1] == kLater);

  sonare::automation::AutomationBoundaryList distinct;
  for (size_t i = 0; i < sonare::automation::AutomationBoundaryList::kCapacity; ++i) {
    REQUIRE(distinct.add(static_cast<double>(i)));
  }
  REQUIRE_FALSE(
      distinct.add(static_cast<double>(sonare::automation::AutomationBoundaryList::kCapacity)));
  REQUIRE(distinct.size == sonare::automation::AutomationBoundaryList::kCapacity);
  REQUIRE(distinct.overflowed);
}

TEST_CASE("AutomationEngine preserves duplicate boundaries before reporting overflow",
          "[automation][regression]") {
  const auto make_lane = [](uint32_t target, double boundary) {
    sonare::automation::AutomationLane lane(target);
    lane.set_points({{0.0, 0.0f, sonare::automation::CurveType::Linear},
                     {boundary, 1.0f, sonare::automation::CurveType::Linear}});
    return lane;
  };

  std::vector<sonare::automation::AutomationLane> duplicate_lanes;
  duplicate_lanes.reserve(65);
  for (uint32_t target = 1; target <= 64; ++target) {
    duplicate_lanes.push_back(make_lane(target, 1.25));
  }
  duplicate_lanes.push_back(make_lane(65, 2.5));

  sonare::automation::AutomationEngine duplicate_engine;
  duplicate_engine.set_lanes(std::move(duplicate_lanes));
  duplicate_engine.acquire_lanes();
  sonare::automation::AutomationBoundaryList duplicate_boundaries;
  duplicate_engine.collect_boundaries(0.0, 3.0, &duplicate_boundaries);
  REQUIRE(duplicate_boundaries.size == 2);
  REQUIRE_FALSE(duplicate_boundaries.overflowed);
  REQUIRE(duplicate_engine.boundary_overflow_count() == 0);

  std::vector<sonare::automation::AutomationLane> distinct_lanes;
  distinct_lanes.reserve(65);
  for (uint32_t target = 1; target <= 65; ++target) {
    distinct_lanes.push_back(make_lane(target, static_cast<double>(target)));
  }

  sonare::automation::AutomationEngine distinct_engine;
  distinct_engine.set_lanes(std::move(distinct_lanes));
  distinct_engine.acquire_lanes();
  sonare::automation::AutomationBoundaryList distinct_boundaries;
  distinct_engine.collect_boundaries(0.0, 66.0, &distinct_boundaries);
  REQUIRE(distinct_boundaries.size == sonare::automation::AutomationBoundaryList::kCapacity);
  REQUIRE(distinct_boundaries.overflowed);
  REQUIRE(distinct_engine.boundary_overflow_count() == 1);
}

TEST_CASE("AutomationEngine resolves targets bound after an interior gap",
          "[automation][regression]") {
  // After unbinding an interior target (leaving the bound range untouched), a
  // parameter bound to a slot AFTER the gap must still be resolved/applied.
  CaptureProcessor p10;
  CaptureProcessor p20;
  CaptureProcessor p30;

  sonare::automation::AutomationEngine engine;
  REQUIRE(engine.bind_target(10, &p10));
  REQUIRE(engine.bind_target(20, &p20));
  REQUIRE(engine.bind_target(30, &p30));

  // Punch an interior gap at the slot that held param 20.
  REQUIRE(engine.unbind_target(20));

  const uint32_t unknown_before = engine.unknown_target_count();

  // Param 30 lives in a slot after the gap; it must still be resolved/applied.
  REQUIRE(engine.set_parameter(30, 0.42f));
  REQUIRE(p30.set_count == 1);
  REQUIRE(p30.last_param == 30);
  REQUIRE_THAT(p30.last_value, WithinAbs(0.42f, 1.0e-6f));

  // Resolving the target must not have been counted as unknown.
  REQUIRE(engine.unknown_target_count() == unknown_before);

  // The cleared slot's param genuinely no longer resolves.
  REQUIRE_FALSE(engine.set_parameter(20, 0.5f));
  REQUIRE(p20.set_count == 0);
  REQUIRE(engine.unknown_target_count() == unknown_before + 1);
}

TEST_CASE("AutomationEngine never pairs a reused slot's id with a superseded processor",
          "[automation][rt][concurrency]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);
  sonare::automation::AutomationLane lane_a(5);
  lane_a.set_points({{0.0, 0.25f, sonare::automation::CurveType::Linear}});
  sonare::automation::AutomationLane lane_b(9);
  lane_b.set_points({{0.0, 0.5f, sonare::automation::CurveType::Linear}});

  HandshakeProcessor pa(5);
  HandshakeProcessor pb(9);
  HandshakeProcessor pc(9);
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_lanes({lane_a, lane_b});
  engine.acquire_lanes();
  REQUIRE(engine.bind_target(5, &pa));  // slot 0
  REQUIRE(engine.bind_target(9, &pb));  // slot 1

  // The reader parks inside pa's write for id 5, before it resolves id 9.
  pa.hold.store(true, std::memory_order_release);
  std::thread reader([&] { engine.apply({}, 0, 64); });
  while (!pa.entered.load(std::memory_order_acquire)) std::this_thread::yield();

  // Rebinding 9 reuses slot 0, which held pa for id 5 when the reader pinned.
  std::atomic<bool> writer_started{false};
  int pb_writes_when_unbind_returned = -1;
  std::thread writer([&] {
    writer_started.store(true, std::memory_order_release);
    engine.unbind_target(5);
    pb_writes_when_unbind_returned = pb.owned_writes.load(std::memory_order_relaxed);
    engine.unbind_target(9);
    engine.bind_target(9, &pc);
  });
  while (!writer_started.load(std::memory_order_acquire)) std::this_thread::yield();
  pa.release.store(true, std::memory_order_release);
  reader.join();
  writer.join();

  // The parked reader resolves 9 from the table it pinned, whatever the writer did meanwhile.
  REQUIRE(pa.owned_writes.load() == 1);
  REQUIRE(pb.owned_writes.load() == 1);
  REQUIRE(pc.owned_writes.load() == 0);
  REQUIRE(pa.foreign_writes.load() == 0);
  REQUIRE(pb.foreign_writes.load() == 0);
  REQUIRE(pc.foreign_writes.load() == 0);
  // The unbind waited for the reader, so pb was still in use until it returned.
  REQUIRE(pb_writes_when_unbind_returned == 1);

  REQUIRE(engine.set_parameter(9, 0.75f));
  REQUIRE(pc.owned_writes.load() == 1);
  REQUIRE(pb.owned_writes.load() == 1);
  REQUIRE_FALSE(engine.set_parameter(5, 0.75f));
  REQUIRE(pa.owned_writes.load() == 1);
}

TEST_CASE("AutomationEngine routes engine-namespace lane values through the param router",
          "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);

  const uint32_t engine_param = kEngineNamespaceMatch | 0x0001u;
  sonare::automation::AutomationLane lane(engine_param);
  lane.set_points({{0.0, 0.0f, sonare::automation::CurveType::Linear},
                   {1.0, 1.0f, sonare::automation::CurveType::Linear}});

  RouterCapture router;
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_engine_param_router(&RouterCapture::route, &router, kEngineNamespaceMask,
                                 kEngineNamespaceMatch);
  engine.set_lanes({lane});
  engine.acquire_lanes();

  sonare::transport::TransportState state{};
  engine.apply(state, 12000, 64);  // 12000 samples @120bpm = ppq 0.5

  REQUIRE(router.call_count == 1);
  REQUIRE(router.last_param == engine_param);
  REQUIRE_THAT(router.last_value, WithinAbs(0.5f, 1.0e-6f));
  REQUIRE(engine.unknown_target_count() == 0);
}

TEST_CASE("AutomationEngine router does not capture non-namespace lanes", "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);

  sonare::automation::AutomationLane lane(7);
  lane.set_points({{0.0, 0.25f, sonare::automation::CurveType::Linear}});

  RouterCapture router;
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_engine_param_router(&RouterCapture::route, &router, kEngineNamespaceMask,
                                 kEngineNamespaceMatch);
  engine.set_lanes({lane});
  engine.acquire_lanes();

  sonare::transport::TransportState state{};
  engine.apply(state, 0, 64);

  // Outside the engine namespace the bound-processor path still applies: with
  // no bound processor the lane counts as an unknown target, never a router hit.
  REQUIRE(router.call_count == 0);
  REQUIRE(engine.unknown_target_count() == 1);

  CaptureProcessor processor;
  REQUIRE(engine.bind_target(7, &processor));
  engine.apply(state, 0, 64);
  REQUIRE(router.call_count == 0);
  REQUIRE(processor.set_count == 1);
  REQUIRE(processor.last_param == 7);
}

TEST_CASE("AutomationEngine counts router-rejected targets as unknown", "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);

  const uint32_t engine_param = kEngineNamespaceMatch | 0x0002u;
  sonare::automation::AutomationLane lane(engine_param);
  lane.set_points({{0.0, 0.5f, sonare::automation::CurveType::Linear}});

  RouterCapture router;
  router.accept = false;
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_engine_param_router(&RouterCapture::route, &router, kEngineNamespaceMask,
                                 kEngineNamespaceMatch);
  engine.set_lanes({lane});
  engine.acquire_lanes();

  sonare::transport::TransportState state{};
  engine.apply(state, 0, 64);

  REQUIRE(router.call_count == 1);
  REQUIRE(engine.unknown_target_count() == 1);
}

TEST_CASE("AutomationEngine skips empty lanes without touching the router", "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);

  sonare::automation::AutomationLane lane(kEngineNamespaceMatch | 0x0001u);  // no points

  RouterCapture router;
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_engine_param_router(&RouterCapture::route, &router, kEngineNamespaceMask,
                                 kEngineNamespaceMatch);
  engine.set_lanes({lane});
  engine.acquire_lanes();

  sonare::transport::TransportState state{};
  engine.apply(state, 0, 64);

  REQUIRE(router.call_count == 0);
  REQUIRE(engine.unknown_target_count() == 0);
}

TEST_CASE("AutomationEngine set_parameter routes engine-namespace ids", "[automation]") {
  sonare::transport::TempoMap tempo;
  tempo.prepare(48000.0);

  const uint32_t engine_param = kEngineNamespaceMatch | 0xFF01u;
  RouterCapture router;
  sonare::automation::AutomationEngine engine;
  engine.prepare(48000.0, &tempo);
  engine.set_engine_param_router(&RouterCapture::route, &router, kEngineNamespaceMask,
                                 kEngineNamespaceMatch);

  REQUIRE(engine.set_parameter(engine_param, -6.0f));
  REQUIRE(router.call_count == 1);
  REQUIRE(router.last_param == engine_param);
  REQUIRE_THAT(router.last_value, WithinAbs(-6.0f, 1.0e-6f));
  REQUIRE(engine.unknown_target_count() == 0);

  router.accept = false;
  REQUIRE_FALSE(engine.set_parameter(engine_param, 0.0f));
  REQUIRE(router.call_count == 2);
  REQUIRE(engine.unknown_target_count() == 1);
}

TEST_CASE("AutomationEngine releases a target whose lane emptied", "[automation]") {
  sonare::automation::AutomationEngine engine;
  ReleaseCapture release;
  engine.set_lane_release_callback(&ReleaseCapture::release, &release);

  sonare::automation::AutomationLane lane(7);
  lane.set_points({{0.0, 0.25f, sonare::automation::CurveType::Linear}});
  engine.set_lanes({lane});
  engine.acquire_lanes();
  // The very first adopt has no previous lane set, so nothing to release yet.
  REQUIRE(release.released.empty());

  sonare::automation::AutomationLane emptied(7);  // no points: the clear path.
  engine.set_lanes({emptied});
  engine.acquire_lanes();

  REQUIRE(release.released == std::vector<uint32_t>{7});
}

TEST_CASE("AutomationEngine releases a target dropped from the lane set entirely", "[automation]") {
  sonare::automation::AutomationEngine engine;
  ReleaseCapture release;
  engine.set_lane_release_callback(&ReleaseCapture::release, &release);

  sonare::automation::AutomationLane lane(9);
  lane.set_points({{0.0, 0.5f, sonare::automation::CurveType::Linear}});
  engine.set_lanes({lane});
  engine.acquire_lanes();
  REQUIRE(release.released.empty());

  engine.set_lanes({});  // target 9 no longer present at all, not just emptied.
  engine.acquire_lanes();

  REQUIRE(release.released == std::vector<uint32_t>{9});
}

TEST_CASE("AutomationEngine does not release a target whose lane keeps its points",
          "[automation]") {
  sonare::automation::AutomationEngine engine;
  ReleaseCapture release;
  engine.set_lane_release_callback(&ReleaseCapture::release, &release);

  sonare::automation::AutomationLane first(3);
  first.set_points({{0.0, 0.1f, sonare::automation::CurveType::Linear}});
  engine.set_lanes({first});
  engine.acquire_lanes();

  sonare::automation::AutomationLane second(3);
  second.set_points({{0.0, 0.9f, sonare::automation::CurveType::Linear}});
  engine.set_lanes({second});
  engine.acquire_lanes();

  REQUIRE(release.released.empty());
}

TEST_CASE("ParameterRegistry enumerates stable metadata", "[automation]") {
  sonare::automation::ParameterRegistry registry;
  REQUIRE(registry.add(
      {20, "gain", "dB", -60.0f, 12.0f, 0.0f, true, sonare::automation::CurveType::Linear}));
  REQUIRE(
      registry.add({10, "mode", "", 0.0f, 3.0f, 0.0f, false, sonare::automation::CurveType::Hold}));

  REQUIRE(registry.parameter_count() == 2);
  sonare::automation::ParameterInfo info{};
  REQUIRE(registry.parameter_info_by_index(0, &info));
  REQUIRE(info.id == 10);
  REQUIRE_FALSE(info.rt_safe);
  REQUIRE(registry.parameter_info(20, &info));
  REQUIRE(info.name == std::string("gain"));
  REQUIRE(registry.parameter_is_realtime_safe(20));
  REQUIRE_FALSE(registry.parameter_is_realtime_safe(10));
}

TEST_CASE("ParameterRegistry refuses the reserved invalid parameter id", "[automation]") {
  // 0 is the engine's "invalid / none" id: AutomationEngine::bind_target and
  // GraphRuntime::bind_parameter both refuse it, so a registration under it
  // would be enumerable but unreachable by bind or set. Refusing it here is what
  // makes every surface agree, since they all register through this method.
  sonare::automation::ParameterRegistry registry;
  REQUIRE_FALSE(registry.add({sonare::automation::kInvalidParameterId, "gain", "dB", 0.0f, 1.0f,
                              0.0f, true, sonare::automation::CurveType::Linear}));
  REQUIRE(registry.parameter_count() == 0);

  sonare::automation::ParameterInfo info{};
  REQUIRE_FALSE(registry.parameter_info(sonare::automation::kInvalidParameterId, &info));

  // The same descriptor under a usable id registers normally.
  REQUIRE(registry.add(
      {1, "gain", "dB", 0.0f, 1.0f, 0.0f, true, sonare::automation::CurveType::Linear}));
  REQUIRE(registry.parameter_count() == 1);
}

TEST_CASE("ParameterRegistry duplicate add leaves existing metadata unchanged", "[automation]") {
  sonare::automation::ParameterRegistry registry;
  REQUIRE(registry.add(
      {20, "gain", "dB", -60.0f, 12.0f, 0.0f, true, sonare::automation::CurveType::Linear}));

  REQUIRE_FALSE(
      registry.add({20, "mode", "", 0.0f, 3.0f, 2.0f, false, sonare::automation::CurveType::Hold}));

  sonare::automation::ParameterInfo info{};
  REQUIRE(registry.parameter_info(20, &info));
  CHECK(info.name == std::string("gain"));
  CHECK(info.unit == std::string("dB"));
  CHECK(info.min_value == -60.0f);
  CHECK(info.max_value == 12.0f);
  CHECK(info.default_value == 0.0f);
  CHECK(info.rt_safe);
  CHECK(info.default_curve == sonare::automation::CurveType::Linear);
}

TEST_CASE("Exponential curve mirrors across zero including zero endpoints", "[automation]") {
  using sonare::AutomationCurve;
  using sonare::interpolate_curve;
  const double pairs[][2] = {{0.0, 1.0}, {1.0, 0.0}, {0.0, 4.0}, {0.5, 2.0}, {0.0, 0.0}};
  for (const auto& p : pairs) {
    for (double t : {0.0, 0.25, 0.5, 0.9, 1.0}) {
      const double pos = interpolate_curve(AutomationCurve::Exponential, p[0], p[1], t);
      const double neg = interpolate_curve(AutomationCurve::Exponential, -p[0], -p[1], t);
      REQUIRE_THAT(neg, WithinAbs(-pos, 1.0e-12));
    }
  }
  // Zero-to-negative stays exponential (not the linear midpoint) at t = 0.5.
  REQUIRE(interpolate_curve(AutomationCurve::Exponential, 0.0, -1.0, 0.5) > -0.01);
  // Strictly opposite signs still fall back to linear.
  REQUIRE_THAT(interpolate_curve(AutomationCurve::Exponential, -1.0, 1.0, 0.5),
               WithinAbs(0.0, 1e-12));
}
