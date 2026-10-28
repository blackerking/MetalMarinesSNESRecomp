/* MM_AOT_SAMPLE=1: sample where the main thread spends its time and print
 * the heaviest functions and source lines at exit. See mm_sampler.c. */
#ifndef MM_SAMPLER_H
#define MM_SAMPLER_H

void MmSamplerStart(void);
void MmSamplerReport(void);

#endif
