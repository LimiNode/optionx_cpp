#pragma once
#ifndef OPTIONX_HEADER_DATA_HPP_INCLUDED
#define OPTIONX_HEADER_DATA_HPP_INCLUDED

/// \file data.hpp
/// \brief Includes headers for bars, ticks, trading, accounts, 
/// bridges, symbols, and events, consolidating them into a single
/// inclusion point for ease of use.
/// \note Headers under data subdirectories are internal components and are
/// intended to be included through this umbrella header.

#include "utils.hpp"
#include "data/market.hpp"
#include "data/IEndpointConfig.hpp"
#include "data/bars.hpp"
#include "data/ticks.hpp"
#include "data/trading.hpp"
#include "data/simulator.hpp"
#include "data/account.hpp"
#include "data/bridge.hpp"
#include "data/symbol.hpp"
#include "data/events.hpp"

#endif // OPTIONX_HEADER_DATA_HPP_INCLUDED
