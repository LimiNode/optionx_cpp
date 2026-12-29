#pragma once
#ifndef OPTIONX_HEADER_DATA_TRADING_TRADE_RECORD_QUERY_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_TRADING_TRADE_RECORD_QUERY_HPP_INCLUDED

/// \file TradeRecordQuery.hpp
/// \brief Defines ordering and pagination for local trade history.

#include <cstddef>

#include "TradeRecordSelection.hpp"

namespace optionx {

    /// \class TradeRecordQuery
    /// \brief List options; only selection is shared with statistics.
    class TradeRecordQuery {
    public:
        TradeRecordSelection selection;
        std::size_t limit = 0;       ///< Maximum records to return (0 = unlimited).
        std::size_t offset = 0;      ///< Skip first N matched records.
        bool ascending = true;       ///< Sort direction (true = ascending by time).

        /// \brief Creates a query that returns all records matching the field filters.
        /// \return Query without a time range.
        static TradeRecordQuery all() {
            return TradeRecordQuery();
        }
    };

} // namespace optionx

#endif // OPTIONX_HEADER_DATA_TRADING_TRADE_RECORD_QUERY_HPP_INCLUDED
