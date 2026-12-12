#include "c_api/sample_bank_binding.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>

#if defined(SONARE_WITH_ARRANGEMENT)
namespace sonare_c_detail {

namespace {

using BankPublisher = sonare::rt::RtPublisher<sonare::midi::synth::SampleBank>;

void forget_expired(SonareSampleBank& bank) noexcept {
  auto& bindings = bank.bindings;
  bindings.erase(std::remove_if(bindings.begin(), bindings.end(),
                                [](const std::weak_ptr<BankPublisher>& p) { return p.expired(); }),
                 bindings.end());
}

}  // namespace

void bind_sample_bank(sonare::midi::synth::NativeSynth& synth, SonareSampleBank& bank) {
  auto publisher = std::make_shared<BankPublisher>();
  const std::lock_guard<std::mutex> lock(bank.mutex);
  forget_expired(bank);
  bank.bindings.push_back(publisher);
  publisher->publish(bank.bank);
  synth.set_sample_bank_publisher(std::move(publisher));
}

void publish_sample_bank_locked(SonareSampleBank& bank) noexcept {
  forget_expired(bank);
  for (const std::weak_ptr<BankPublisher>& binding : bank.bindings) {
    // A publisher overflowing its ring coalesces, so a publish never fails.
    if (const std::shared_ptr<BankPublisher> publisher = binding.lock()) {
      publisher->publish(bank.bank);
    }
  }
}

}  // namespace sonare_c_detail
#endif  // defined(SONARE_WITH_ARRANGEMENT)
