#pragma once

#include <cstdint>

#if !defined(__SIZEOF_INT128__)
#include <boost/int128/int128.hpp>
#endif

namespace nim::detail {

#if defined(__SIZEOF_INT128__)
using int128 = __int128;
using uint128 = unsigned __int128;
#else
using int128 = boost::int128::int128;
using uint128 = boost::int128::uint128;
#endif

} // namespace nim::detail
