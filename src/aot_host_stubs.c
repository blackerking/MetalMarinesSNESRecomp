/* Symbols the shared runtime expects its *host* to own.
 *
 * `runner/src/common_rtl.c` dereferences `g_spc_player`, but there is no
 * `spc_player.c` anywhere in the runner -- only `spc_player.h`, which declares
 * the pointer `extern`. The desktop host is what normally defines and installs
 * it, which is one concrete illustration of why Phase 2's host has to come
 * from `runner/src/desktop/mmx23_host_main.inc` rather than being grown out of
 * this project's Phase-1 `src/main.c`: the runtime is written against a host
 * contract, not against a free-standing library.
 *
 * Metal Marines drives the real SPC700 core (`snes/spc.c`) through the APU
 * model, so it wants no HLE player at all. A null pointer is the correct
 * value; `common_rtl.c` only reaches it on the HLE path this game never takes.
 *
 * This file exists so `-DMETALMARINES_AOT=ON` can link and the remaining
 * errors are the *interesting* ones. Retire it once the real host is in.
 */
#include "spc_player.h"

SpcPlayer *g_spc_player = NULL;
