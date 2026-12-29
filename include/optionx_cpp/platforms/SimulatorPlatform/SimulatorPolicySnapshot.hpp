#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_POLICY_SNAPSHOT_HPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_POLICY_SNAPSHOT_HPP_INCLUDED

/// \file SimulatorPolicySnapshot.hpp
/// \brief Validated immutable rules for offline execution.

namespace optionx::platforms::simulator {

    /// \class SimulatorPolicySnapshot
    /// \brief Owning validated policy value with no mutable configuration access.
    class SimulatorPolicySnapshot {
    public:
        /// \brief Copies and validates configuration once; failure never yields a snapshot.
        static std::optional<SimulatorPolicySnapshot> create(
                SimulatorPolicy policy, SimulatorPolicyError* error = nullptr) {
            const auto status = policy.validate();
            if (error) *error = status;
            if (status != SimulatorPolicyError::NONE) return std::nullopt;
            policy.compile_payouts();
            std::sort(policy.rules.begin(), policy.rules.end(),
                [](const SimulatorRule& a, const SimulatorRule& b) {
                    return SimulatorPolicy::rule_less(&a, &b);
                });
            return SimulatorPolicySnapshot(std::move(policy));
        }

        /// \brief Resolves in O(log S + log X + R), without configuration validation.
        SimulatorPolicyResult resolve(const SimulatorPolicyRequest& request) const {
            return m_policy.resolve_validated(request, true);
        }

        /// \brief Returns the frozen configuration version.
        std::uint32_t version() const noexcept { return m_policy.version; }

    private:
        explicit SimulatorPolicySnapshot(SimulatorPolicy policy) : m_policy(std::move(policy)) {}
        SimulatorPolicy m_policy;
    };

} // namespace optionx::platforms::simulator

namespace optionx::platforms {

    using simulator::SimulatorPolicySnapshot;

} // namespace optionx::platforms

#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_POLICY_SNAPSHOT_HPP_INCLUDED
