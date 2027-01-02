#pragma once

#include <cmath>


namespace TXP
{
namespace callback
{

/// Calculates a random number in the range [0, 1) deterministically (for gameplay purposes).
float_t calc_determ_rand_val_01_exclusive_callback();

}  // namespace callback
}  // namespace TXP
