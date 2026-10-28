/* Game-specific RAM variable declarations for Metal Marines.
 *
 * Scaffold: just the framework-protocol variables the shared runner expects.
 * Populate with named Metal Marines RAM regions as they're identified
 * (game-state byte, sprite/tile tables, mission-data pointers, etc.) as
 * bring-up proceeds -- for now generated code addresses memory by raw
 * offset.
 */

#ifndef VARIABLES_H
#define VARIABLES_H

#include "types.h"

/* g_ram is declared by snesrecomp/runner/src/common_rtl.h. */

/* RAM knowledge for this ROM lives in docs/RAM_MAP.md, and routine
 * addresses in docs/SYMBOL_MAP.md -- deliberately kept out of this header,
 * which is for build-time declarations rather than documentation of the
 * ROM. (Convention adopted from ar-recomp; see
 * docs/HARMONIZATION_ar-recomp.md.)
 *
 * Nothing below is declared yet: generated code still addresses memory by
 * raw offset, and no bank cfg names any address. The Verified entries in
 * docs/SYMBOL_MAP.md are the raw material for populating recomp/bank*.cfg
 * once the AOT/CpuState tier is wired.
 *
 * One caveat worth repeating here, because it has already caused two
 * false conclusions: direct-page addresses depend on the D register, which
 * is NOT always zero in this ROM. `dp $18` under D=$1300 is $1318 and
 * means something completely unrelated. Confirm D (MM_ADDR_TRACE prints
 * it) before trusting any direct-page reading.
 */

#endif /* VARIABLES_H */
