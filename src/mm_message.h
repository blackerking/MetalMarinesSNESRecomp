/* See src/mm_message.c. Both are no-ops outside the unified tier. */
#ifndef MM_MESSAGE_H
#define MM_MESSAGE_H

#ifndef MM_UNIFIED_TIER
#define MM_UNIFIED_TIER 0
#endif

/* Register the native message body, if MM_MSG_NATIVE is set in the
 * environment. Called once, after the ROM is loaded. */
void MmMessageInstall(void);

/* Say how often it was reached. Called once, on the way out. */
void MmMessageReport(void);

/* Called once, with the ROM the host is running. When the host is not
 * drawing Bowman, his own engine is hooked back up -- the `bowman` step in
 * tools/build_unified.py unhooks it unconditionally, and without this the
 * briefing box is simply empty. */
void MmMessageRestoreBowman(unsigned char *rom, long size);

/* Once a frame, after the guest's logic. Bowman's screen asks for a
 * character by way of the trampoline at $00:DF00 (tools/build_unified.py),
 * which sets $7E:1BE0; this answers the request and clears it. */
void MmMessageDrive(void);

#endif
