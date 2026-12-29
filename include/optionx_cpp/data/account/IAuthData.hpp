#pragma once
#ifndef OPTIONX_HEADER_DATA_ACCOUNT_I_AUTH_DATA_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_ACCOUNT_I_AUTH_DATA_HPP_INCLUDED

/// \file IAuthData.hpp
/// \brief Defines the IAuthData interface for handling authorization data and authentication status.

#include <nlohmann/json.hpp>
#include <functional>
#include <list>

namespace optionx {

    /// \class IAuthData
    /// \brief Interface for handling authorization data used in API connections.
    class IAuthData : public IPlatformConfig {
    public:
        IAuthData() = default;

        /// \brief Copies authorization data base state without runtime callbacks.
        IAuthData(const IAuthData&) {}

        /// \brief Assigns authorization data base state without copying callbacks.
        /// \details Existing callbacks registered on this object are kept.
        IAuthData& operator=(const IAuthData&) noexcept {
            return *this;
        }

        /// \typedef callback_t
        /// \brief Callback type for handling authorization success or failure.
        ///
        /// The callback receives:
        /// - `success` - `true` if authentication was successful, otherwise `false`.
        /// - `message` - Additional message describing the authentication result.
        using callback_t = std::function<void(bool success, const std::string& message)>;

        /// \brief Serializes authorization data into a JSON object.
        /// \param j JSON object to hold serialized data.
        virtual void to_json(nlohmann::json& j) const = 0;

        /// \brief Deserializes authorization data from a JSON object.
        /// \param j JSON object containing authorization data.
        virtual void from_json(const nlohmann::json& j) = 0;

        /// \brief Validates the authorization data with detailed error message.
        /// \return A pair where the first element is true if data is valid, and the second element contains an error message in case of failure.
        virtual std::pair<bool, std::string> validate() const = 0;

        /// \brief Clones the authorization data instance as a unique pointer.
        /// \details Implementations should return a data snapshot without
        /// registered runtime callbacks.
        /// \return A `std::unique_ptr<IAuthData>` pointing to the cloned instance.
        virtual std::unique_ptr<IAuthData> clone_unique() const = 0;

        /// \brief Clones the authorization data instance as a shared pointer.
        /// \details Implementations should return a data snapshot without
        /// registered runtime callbacks.
        /// \return A `std::shared_ptr<IAuthData>` pointing to the cloned instance.
        virtual std::shared_ptr<IAuthData> clone_shared() const = 0;

        /// \brief Retrieves the API type associated with this authorization data.
        /// \return The `PlatformType` associated with this authentication data.
        PlatformType platform_type() const override = 0;

        /// \brief Registers a callback to handle authorization results.
        /// \param callback A function to be called with the authentication result.
        void add_callback(callback_t callback) {
            m_callbacks.push_back(std::move(callback));
        }

        /// \brief Dispatches all registered authorization callbacks with the authentication result.
        /// \param success `true` if authentication succeeded, otherwise `false`.
        /// \param message A message providing additional details about the authentication outcome.
        void dispatch_callbacks(bool success, const std::string& message) const {
            for (const auto& callback : m_callbacks) {
                callback(success, message);
            }
        }

        /// \brief Virtual destructor for `IAuthData`.
        virtual ~IAuthData() = default;

    private:
        std::list<callback_t> m_callbacks; ///< List of callbacks to notify about authentication results.
    }; // class IAuthData

} // namespace optionx

#endif // OPTIONX_HEADER_DATA_ACCOUNT_I_AUTH_DATA_HPP_INCLUDED
