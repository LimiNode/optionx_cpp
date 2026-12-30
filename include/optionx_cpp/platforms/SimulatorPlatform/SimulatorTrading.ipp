#pragma once
#ifndef OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_TRADING_IPP_INCLUDED
#define OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_TRADING_IPP_INCLUDED

/// \file SimulatorTrading.ipp
/// \brief Bind queued requests and project the core's public execution evidence.

namespace optionx::platforms {

inline bool SimulatorPlatform::place_trade(std::unique_ptr<TradeRequest> input) {
    if (!input || !accepting()) return false;
    Request request(std::move(input));
    std::lock_guard<std::mutex> lock(m_admission);
    if (!accepting() || !m_remaining) return false;
    const auto id = request->trade_id;
    if (id && !m_trade_ids.insert(id).second) return false;
    const auto cancel = [this, request] { fail(request, TradeErrorCode::CANCELED_TRADE); };
    // post_task never calls the host inline. Base shutdown drains both paths before destruction.
    if (!post_task([this, request, cancel] {
        if (m_closing) cancel();
        else execute(request);
    }, cancel)) {
        if (id) m_trade_ids.erase(id);
        return false;
    }
    --m_remaining;
    return true;
}

inline void SimulatorPlatform::execute(const Request& request) {
    if (!request->trade_id) {
        TradeId id = 0;
        invoke([&] {
            const auto& allocate = on_trade_id();
            if (allocate) id = allocate();
        });
        if (id) {
            std::lock_guard<std::mutex> lock(m_admission);
            if (m_trade_ids.insert(id).second) request->trade_id = id;
        }
    }
    if (m_closing) return fail(request, TradeErrorCode::CANCELED_TRADE);
    auto order = m_mapper->order(*request);
    if (!order) return fail(request, TradeErrorCode::INVALID_REQUEST);
    invoke([&] {
        m_event_bus.notify(events::TradingConditionUpdateEvent(
            m_info->conditions(AccountInfoRequest(request, AccountInfoType::PAYOUT))));
    });
    if (m_closing) return fail(request, TradeErrorCode::CANCELED_TRADE);
    const auto command = m_core->enqueue(std::move(*order), [this](const SimulatorTrade& trade) {
        deliver(trade);
    });
    if (!command) return fail(request, TradeErrorCode::INVALID_REQUEST);
    m_requests.push_back(request);
}

inline void SimulatorPlatform::fail(const Request& request, TradeErrorCode error) {
    TradeResult result;
    result.trade_id = request->trade_id;
    result.amount = request->amount;
    result.account_type = AccountType::DEMO;
    result.platform_type = PlatformType::SIMULATOR;
    result.currency = m_core->account().config.currency;
    result.error_code = error;
    result.trade_state = result.live_state = error == TradeErrorCode::CANCELED_TRADE
        ? TradeState::CANCELED_TRADE : TradeState::OPEN_ERROR;
    result.place_date = now_ms();
    dispatch(request, result);
}

inline void SimulatorPlatform::dispatch(const Request& request, const TradeResult& result) {
    invoke([&] {
        const auto* snapshot = &result;
        request->dispatch_callbacks_guarded(request, snapshot, [this] { ++m_callback_errors; });
    });
    invoke([&] {
        const auto& callback = on_trade_result();
        if (callback) callback(request->clone_unique(), result.clone_unique());
    });
}

inline void SimulatorPlatform::deliver(const SimulatorTrade& trade) {
    auto& slot = m_requests.at(static_cast<std::size_t>(trade.command_id - 1));
    auto request = slot;
    if (trade.callback_ms) {
        // Release callback captures after final delivery, retaining only the owned data binding.
        slot = std::make_shared<TradeRequest>(*request);
        publish();
    }
    auto result = m_mapper->result(*request, trade, now_ms());
    if (!result) {
        if (!trade.open_ms) return fail(request, TradeErrorCode::INVALID_REQUEST);
        result.emplace();
        result->platform_type = PlatformType::SIMULATOR;
        result->trade_id = request->trade_id;
        result->trade_state = TradeState::CHECK_ERROR;
        result->live_state = TradeState::IN_PROGRESS;
        result->error_code = TradeErrorCode::PARSING_ERROR;
    }
    if (auto amount = m_mapper->balance(m_core->account())) result->set_balance(*amount);
    dispatch(request, *result);
}

inline std::optional<TradeResult> SimulatorPlatform::lookup(const TradeResultQuery& query) const {
    // The suffix is only a bounded index hint. Always verify the full scope and optional IDs.
    const auto pos = query.option_hash.rfind(':');
    if (pos == std::string::npos) return {};
    std::uint64_t id = 0;
    const auto* end = query.option_hash.data() + query.option_hash.size();
    const auto parsed = std::from_chars(query.option_hash.data() + pos + 1, end, id);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !id || id > m_requests.size()) return {};
    const auto trade = m_core->query(id);
    const auto& request = *m_requests[static_cast<std::size_t>(id - 1)];
    if (!trade || !m_mapper->matches(query, request, *trade)) return {};
    return m_mapper->result(request, *trade, now_ms());
}

inline bool SimulatorPlatform::fetch_trade_result(
        TradeResultQuery query, std::unique_ptr<TradeResult> seed, trade_result_check_callback_t callback) {
    if (!accepting() || !callback) return false;
    if (seed) {
        if (!query.trade_id) query.trade_id = seed->trade_id;
        if (!query.option_id) query.option_id = seed->option_id;
        if (query.option_hash.empty()) query.option_hash = seed->option_hash;
        if ((seed->platform_type != PlatformType::UNKNOWN && seed->platform_type != platform_type()) ||
            (seed->account_type != AccountType::UNKNOWN && seed->account_type != AccountType::DEMO) ||
            (seed->currency != CurrencyType::UNKNOWN && seed->currency != get_info<CurrencyType>(AccountInfoType::CURRENCY)) ||
            (seed->trade_id && seed->trade_id != query.trade_id) ||
            (seed->option_id && seed->option_id != query.option_id) ||
            (!seed->option_hash.empty() && seed->option_hash != query.option_hash)) return false;
    }
    if (query.option_hash.empty()) return false;
    auto complete = [this, query = std::move(query), callback = std::move(callback)] {
        invoke([&] {
            auto result = m_closing ? std::optional<TradeResult>{} : lookup(query);
            if (!result) {
                result.emplace();
                result->trade_id = query.trade_id;
                result->platform_type = PlatformType::SIMULATOR;
                result->trade_state = TradeState::CHECK_ERROR;
                result->error_code = m_closing ? TradeErrorCode::CLIENT_FORCED_CLOSE : TradeErrorCode::INVALID_REQUEST;
            }
            callback(result->clone_unique());
        });
    };
    return post_task(complete, complete);
}

inline TradeHistoryResult SimulatorPlatform::history(const TradeHistoryRequest& request) const {
    std::vector<TradeRecord> rows;
    for (std::size_t index = 0; index < m_requests.size(); ++index) {
        const auto trade = m_core->query(index + 1);
        if (!trade || trade->phase != SimulatorTradePhase::SETTLED || !trade->callback_ms) continue;
        const auto& original = *m_requests[index];
        const auto result = m_mapper->result(original, *trade, now_ms());
        if (!result) return TradeHistoryResult::fail("Simulator result projection failed");
        auto record = TradeRecord::from_trade(original, *result);
        if (request.range_mode != TimeRangeMode::NONE) {
            const auto time = select_timestamp_ms(record, request.time_field);
            if (time < request.start_ms || time > request.stop_ms ||
                (time == request.stop_ms && request.range_mode == TimeRangeMode::HALF_OPEN)) continue;
        }
        if (record.comment.empty()) record.comment = request.comment;
        rows.push_back(std::move(record));
    }
    return TradeHistoryResult::ok(std::move(rows));
}

inline bool SimulatorPlatform::fetch_trade_history(
        const TradeHistoryRequest& request, trade_history_callback_t callback) {
    if (!accepting() || !callback || !request.has_valid_range() ||
        request.time_field < TradeRecordTimeField::AUTO || request.time_field > TradeRecordTimeField::CLOSE_DATE ||
        (request.range_mode != TimeRangeMode::NONE && request.range_mode != TimeRangeMode::CLOSED &&
         request.range_mode != TimeRangeMode::HALF_OPEN)) return false;
    auto complete = [this, request, callback = std::move(callback)] {
        invoke([&] {
            callback(m_closing ? TradeHistoryResult::fail("Simulator stopped") : history(request));
        });
    };
    return post_task(complete, complete);
}

} // namespace optionx::platforms

#endif // OPTIONX_HEADER_PLATFORMS_SIMULATOR_PLATFORM_SIMULATOR_TRADING_IPP_INCLUDED
