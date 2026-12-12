/* SPDX-License-Identifier: Apache-2.0 */

#ifndef SF57_QA_AUDIO_H
#define SF57_QA_AUDIO_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Give each work item a fresh zero-initialized job. Keep it alive through
 * the completion callback, which can then read frames (16 frames per ms).
 * Only stop/cancel access the job concurrently with the blocking worker.
 */

struct sf57_qa_audio_s
{
  unsigned int control;
  unsigned int frames;
};

/* Worker calls return 0 or -errno. The binding supplies a package-specific
 * cache/record.wav path. PCM is mono, 16 kHz, signed little-endian
 * 16-bit. Record for 1..60000 ms. Playback gain is 0..100 percent.
 */

int sf57_qa_record(struct sf57_qa_audio_s *job, const char *path,
                   unsigned int duration_ms);
int sf57_qa_play(struct sf57_qa_audio_s *job, const char *path,
                 unsigned int volume);

/* Nonblocking, including before the worker has started. Stop saves completed
 * recording buffers, cancel discards them. Both interrupt playback.
 */

void sf57_qa_stop(struct sf57_qa_audio_s *job);
void sf57_qa_cancel(struct sf57_qa_audio_s *job);
bool sf57_qa_busy(void);

#ifdef __cplusplus
}
#endif

#endif /* SF57_QA_AUDIO_H */
