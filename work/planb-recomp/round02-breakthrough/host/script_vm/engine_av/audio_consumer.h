#ifndef ENGINE_AV_AUDIO_CONSUMER_H
#define ENGINE_AV_AUDIO_CONSUMER_H

#include <stdbool.h>
#include <stdint.h>

#define AC_MAX_CHANNELS 8u
#define AC_MAX_CLIPS 16u
#define AC_MAX_COMPLETIONS 64u

typedef enum AcError {
    AC_OK = 0,
    AC_ERR_INVALID,
    AC_ERR_CAPACITY,
    AC_ERR_CHANNEL,
    AC_ERR_CHANNEL_BUSY,
    AC_ERR_MISSING_CLIP,
    AC_ERR_DUPLICATE_CLIP,
    AC_ERR_STALE_CALLBACK,
    AC_ERR_NOT_ACTIVE,
    AC_ERR_BAD_CURSOR
} AcError;

typedef enum AcChannelState {
    AC_STATE_IDLE = 0,
    AC_STATE_PLAYING,
    AC_STATE_FADING_OUT,
    AC_STATE_PAUSED
} AcChannelState;

typedef enum AcDoneReason {
    AC_DONE_NONE = 0,
    AC_DONE_CLIP_END,
    AC_DONE_STOPPED,
    AC_DONE_FADE_OUT,
    AC_DONE_EARLY_END,
    AC_DONE_SKIPPED
} AcDoneReason;

typedef struct AcOrigin {
    uint32_t script_id;
    uint32_t statement_no;
    uint32_t caller_thread;
} AcOrigin;

typedef struct AcClip {
    bool used;
    uint32_t clip_id;
    uint32_t sample_count;
} AcClip;

typedef struct AcChannel {
    AcChannelState state;
    uint32_t cue_id;
    uint32_t clip_id;
    uint32_t generation;
    uint32_t sample_cursor;
    uint32_t clip_length;
    uint32_t volume;
    uint32_t target_volume;
    uint32_t fade_from;
    uint32_t fade_to;
    uint32_t fade_total;
    uint32_t fade_elapsed;
    bool loop;
    AcOrigin origin;
} AcChannel;

typedef struct AcCompletion {
    uint32_t cue_id;
    uint32_t channel;
    uint32_t generation;
    uint32_t clip_id;
    uint32_t sample_cursor;
    uint32_t clip_length;
    uint32_t volume;
    AcDoneReason reason;
    AcOrigin origin;
} AcCompletion;

typedef struct AcStats {
    uint32_t mixed_frames;
    uint32_t silent_frames;
    uint32_t active_mix_frames;
    uint32_t underrun_frames;
    uint32_t play_ok;
    uint32_t stop_calls;
    uint32_t skip_calls;
    uint32_t early_end_calls;
    uint32_t missing_clip_errors;
    uint32_t busy_channel_errors;
    uint32_t stale_callback_errors;
    uint32_t completion_count;
    uint32_t completion_overflow;
    uint32_t fade_frames;
    uint32_t loop_wraps;
    uint32_t paused_frames;
} AcStats;

typedef struct AcConsumer {
    bool muted;
    AcClip clips[AC_MAX_CLIPS];
    AcChannel channels[AC_MAX_CHANNELS];
    uint32_t generation_counter[AC_MAX_CHANNELS];
    AcCompletion completions[AC_MAX_COMPLETIONS];
    uint32_t completion_count;
    AcStats stats;
} AcConsumer;

void ac_init(AcConsumer *consumer, bool muted);
void ac_set_muted(AcConsumer *consumer, bool muted);
AcError ac_register_clip(AcConsumer *consumer, uint32_t clip_id,
                         uint32_t sample_count);
AcError ac_play(AcConsumer *consumer, uint32_t channel, uint32_t cue_id,
                uint32_t clip_id, uint32_t volume, bool loop,
                uint32_t fade_in_frames, const AcOrigin *origin,
                uint32_t *out_generation);
AcError ac_stop(AcConsumer *consumer, uint32_t channel,
                uint32_t fade_out_frames);
AcError ac_skip(AcConsumer *consumer, uint32_t channel);
AcError ac_pause(AcConsumer *consumer, uint32_t channel);
AcError ac_resume(AcConsumer *consumer, uint32_t channel);
AcError ac_finish_early(AcConsumer *consumer, uint32_t channel,
                        uint32_t generation, uint32_t samples_played);
AcError ac_advance(AcConsumer *consumer, uint32_t frames);
uint32_t ac_completion_count(const AcConsumer *consumer);
const AcCompletion *ac_completion_at(const AcConsumer *consumer,
                                     uint32_t index);
uint32_t ac_active_channels(const AcConsumer *consumer);
const char *ac_state_name(AcChannelState state);
const char *ac_reason_name(AcDoneReason reason);
const char *ac_error_name(AcError error);

#endif
