#include "audio_consumer.h"

#include <string.h>

static uint32_t fade_volume(uint32_t from, uint32_t to, uint32_t elapsed,
                            uint32_t total)
{
    uint64_t diff;
    if (total == 0u || elapsed >= total)
        return to;
    if (to >= from) {
        diff = (uint64_t)(to - from) * (uint64_t)elapsed;
        return from + (uint32_t)(diff / (uint64_t)total);
    }
    diff = (uint64_t)(from - to) * (uint64_t)elapsed;
    return from - (uint32_t)(diff / (uint64_t)total);
}

static void emit_completion(AcConsumer *consumer, uint32_t channel_index,
                            AcDoneReason reason, uint32_t cursor,
                            uint32_t volume)
{
    const AcChannel *channel = &consumer->channels[channel_index];
    if (consumer->completion_count < AC_MAX_COMPLETIONS) {
        AcCompletion *out =
            &consumer->completions[consumer->completion_count];
        out->cue_id = channel->cue_id;
        out->channel = channel_index;
        out->generation = channel->generation;
        out->clip_id = channel->clip_id;
        out->sample_cursor = cursor;
        out->clip_length = channel->clip_length;
        out->volume = volume;
        out->reason = reason;
        out->origin = channel->origin;
        consumer->completion_count++;
        consumer->stats.completion_count++;
    } else {
        consumer->stats.completion_overflow++;
    }
}

static void finish_channel(AcConsumer *consumer, uint32_t channel_index,
                           AcDoneReason reason, uint32_t cursor,
                           uint32_t volume)
{
    AcChannel *channel = &consumer->channels[channel_index];
    channel->sample_cursor = cursor;
    channel->volume = volume;
    emit_completion(consumer, channel_index, reason, cursor, volume);
    channel->state = AC_STATE_IDLE;
    channel->fade_total = 0u;
    channel->fade_elapsed = 0u;
}

static const AcClip *find_clip(const AcConsumer *consumer, uint32_t clip_id)
{
    uint32_t i;
    for (i = 0u; i < AC_MAX_CLIPS; ++i) {
        if (consumer->clips[i].used &&
            consumer->clips[i].clip_id == clip_id)
            return &consumer->clips[i];
    }
    return 0;
}

void ac_init(AcConsumer *consumer, bool muted)
{
    if (consumer == 0)
        return;
    memset(consumer, 0, sizeof(*consumer));
    consumer->muted = muted;
}

void ac_set_muted(AcConsumer *consumer, bool muted)
{
    if (consumer != 0)
        consumer->muted = muted;
}

AcError ac_register_clip(AcConsumer *consumer, uint32_t clip_id,
                         uint32_t sample_count)
{
    uint32_t i;
    uint32_t free_slot = AC_MAX_CLIPS;
    if (consumer == 0 || clip_id == 0u || sample_count == 0u)
        return AC_ERR_INVALID;
    for (i = 0u; i < AC_MAX_CLIPS; ++i) {
        if (consumer->clips[i].used) {
            if (consumer->clips[i].clip_id == clip_id)
                return AC_ERR_DUPLICATE_CLIP;
        } else if (free_slot == AC_MAX_CLIPS) {
            free_slot = i;
        }
    }
    if (free_slot == AC_MAX_CLIPS)
        return AC_ERR_CAPACITY;
    consumer->clips[free_slot].used = true;
    consumer->clips[free_slot].clip_id = clip_id;
    consumer->clips[free_slot].sample_count = sample_count;
    return AC_OK;
}

AcError ac_play(AcConsumer *consumer, uint32_t channel, uint32_t cue_id,
                uint32_t clip_id, uint32_t volume, bool loop,
                uint32_t fade_in_frames, const AcOrigin *origin,
                uint32_t *out_generation)
{
    AcChannel *ch;
    const AcClip *clip;
    uint32_t next_generation;

    if (consumer == 0 || origin == 0 || channel >= AC_MAX_CHANNELS ||
        cue_id == 0u || volume > 100u)
        return AC_ERR_INVALID;
    if (origin->script_id == 0u || origin->statement_no == 0u ||
        origin->caller_thread == 0u)
        return AC_ERR_INVALID;
    ch = &consumer->channels[channel];
    if (ch->state != AC_STATE_IDLE) {
        consumer->stats.busy_channel_errors++;
        return AC_ERR_CHANNEL_BUSY;
    }
    clip = find_clip(consumer, clip_id);
    if (clip == 0) {
        consumer->stats.missing_clip_errors++;
        return AC_ERR_MISSING_CLIP;
    }

    next_generation = consumer->generation_counter[channel] + 1u;
    if (next_generation == 0u)
        next_generation = 1u;
    consumer->generation_counter[channel] = next_generation;

    ch->state = AC_STATE_PLAYING;
    ch->cue_id = cue_id;
    ch->clip_id = clip_id;
    ch->generation = next_generation;
    ch->sample_cursor = 0u;
    ch->clip_length = clip->sample_count;
    ch->target_volume = volume;
    ch->loop = loop;
    ch->origin = *origin;
    if (fade_in_frames > 0u) {
        ch->volume = 0u;
        ch->fade_from = 0u;
        ch->fade_to = volume;
        ch->fade_total = fade_in_frames;
        ch->fade_elapsed = 0u;
    } else {
        ch->volume = volume;
        ch->fade_from = volume;
        ch->fade_to = volume;
        ch->fade_total = 0u;
        ch->fade_elapsed = 0u;
    }
    consumer->stats.play_ok++;
    if (out_generation != 0)
        *out_generation = next_generation;
    return AC_OK;
}

AcError ac_stop(AcConsumer *consumer, uint32_t channel,
                uint32_t fade_out_frames)
{
    AcChannel *ch;
    if (consumer == 0 || channel >= AC_MAX_CHANNELS)
        return AC_ERR_INVALID;
    ch = &consumer->channels[channel];
    if (ch->state == AC_STATE_IDLE)
        return AC_ERR_NOT_ACTIVE;
    if (fade_out_frames == 0u) {
        consumer->stats.stop_calls++;
        finish_channel(consumer, channel, AC_DONE_STOPPED, ch->sample_cursor,
                       ch->volume);
        return AC_OK;
    }
    if (ch->state == AC_STATE_PAUSED)
        return AC_ERR_INVALID;
    consumer->stats.stop_calls++;
    ch->state = AC_STATE_FADING_OUT;
    ch->fade_from = ch->volume;
    ch->fade_to = 0u;
    ch->fade_total = fade_out_frames;
    ch->fade_elapsed = 0u;
    return AC_OK;
}

AcError ac_skip(AcConsumer *consumer, uint32_t channel)
{
    AcChannel *ch;
    if (consumer == 0 || channel >= AC_MAX_CHANNELS)
        return AC_ERR_INVALID;
    ch = &consumer->channels[channel];
    if (ch->state == AC_STATE_IDLE)
        return AC_ERR_NOT_ACTIVE;
    consumer->stats.skip_calls++;
    finish_channel(consumer, channel, AC_DONE_SKIPPED, ch->clip_length,
                   ch->volume);
    return AC_OK;
}

AcError ac_pause(AcConsumer *consumer, uint32_t channel)
{
    AcChannel *ch;
    if (consumer == 0 || channel >= AC_MAX_CHANNELS)
        return AC_ERR_INVALID;
    ch = &consumer->channels[channel];
    if (ch->state == AC_STATE_PLAYING) {
        ch->state = AC_STATE_PAUSED;
        return AC_OK;
    }
    if (ch->state == AC_STATE_FADING_OUT)
        return AC_ERR_INVALID;
    return AC_ERR_NOT_ACTIVE;
}

AcError ac_resume(AcConsumer *consumer, uint32_t channel)
{
    AcChannel *ch;
    if (consumer == 0 || channel >= AC_MAX_CHANNELS)
        return AC_ERR_INVALID;
    ch = &consumer->channels[channel];
    if (ch->state != AC_STATE_PAUSED)
        return AC_ERR_NOT_ACTIVE;
    ch->state = AC_STATE_PLAYING;
    return AC_OK;
}

AcError ac_finish_early(AcConsumer *consumer, uint32_t channel,
                        uint32_t generation, uint32_t samples_played)
{
    AcChannel *ch;
    if (consumer == 0 || channel >= AC_MAX_CHANNELS)
        return AC_ERR_INVALID;
    ch = &consumer->channels[channel];
    if (ch->generation != generation) {
        consumer->stats.stale_callback_errors++;
        return AC_ERR_STALE_CALLBACK;
    }
    if (ch->state == AC_STATE_IDLE)
        return AC_ERR_NOT_ACTIVE;
    if (samples_played > ch->clip_length ||
        samples_played < ch->sample_cursor)
        return AC_ERR_BAD_CURSOR;
    consumer->stats.early_end_calls++;
    finish_channel(consumer, channel, AC_DONE_EARLY_END, samples_played,
                   ch->volume);
    return AC_OK;
}

AcError ac_advance(AcConsumer *consumer, uint32_t frames)
{
    uint32_t frame;
    if (consumer == 0)
        return AC_ERR_INVALID;
    for (frame = 0u; frame < frames; ++frame) {
        uint32_t active = 0u;
        uint32_t i;

        for (i = 0u; i < AC_MAX_CHANNELS; ++i) {
            AcChannelState state = consumer->channels[i].state;
            if (state == AC_STATE_PLAYING || state == AC_STATE_FADING_OUT)
                active++;
        }
        consumer->stats.mixed_frames++;
        if (consumer->muted)
            consumer->stats.silent_frames++;
        if (active > 0u)
            consumer->stats.active_mix_frames++;
        else
            consumer->stats.underrun_frames++;

        for (i = 0u; i < AC_MAX_CHANNELS; ++i) {
            AcChannel *ch = &consumer->channels[i];
            uint32_t next;

            if (ch->state == AC_STATE_PAUSED) {
                consumer->stats.paused_frames++;
                continue;
            }
            if (ch->state != AC_STATE_PLAYING &&
                ch->state != AC_STATE_FADING_OUT)
                continue;

            next = ch->sample_cursor + 1u;
            if (next >= ch->clip_length) {
                if (ch->state == AC_STATE_PLAYING && ch->loop) {
                    ch->sample_cursor = next - ch->clip_length;
                    consumer->stats.loop_wraps++;
                } else {
                    finish_channel(consumer, i, AC_DONE_CLIP_END,
                                   ch->clip_length, ch->volume);
                    continue;
                }
            } else {
                ch->sample_cursor = next;
            }

            if (ch->fade_total > 0u) {
                ch->fade_elapsed++;
                consumer->stats.fade_frames++;
                ch->volume =
                    fade_volume(ch->fade_from, ch->fade_to,
                                ch->fade_elapsed, ch->fade_total);
                if (ch->fade_elapsed >= ch->fade_total) {
                    ch->fade_elapsed = ch->fade_total;
                    ch->volume = ch->fade_to;
                    if (ch->state == AC_STATE_FADING_OUT) {
                        finish_channel(consumer, i, AC_DONE_FADE_OUT,
                                       ch->sample_cursor, 0u);
                        continue;
                    }
                    ch->fade_total = 0u;
                }
            }
        }
    }
    return AC_OK;
}

uint32_t ac_completion_count(const AcConsumer *consumer)
{
    return consumer == 0 ? 0u : consumer->completion_count;
}

const AcCompletion *ac_completion_at(const AcConsumer *consumer,
                                     uint32_t index)
{
    if (consumer == 0 || index >= consumer->completion_count)
        return 0;
    return &consumer->completions[index];
}

uint32_t ac_active_channels(const AcConsumer *consumer)
{
    uint32_t i;
    uint32_t count = 0u;
    if (consumer == 0)
        return 0u;
    for (i = 0u; i < AC_MAX_CHANNELS; ++i) {
        if (consumer->channels[i].state != AC_STATE_IDLE)
            count++;
    }
    return count;
}

const char *ac_state_name(AcChannelState state)
{
    switch (state) {
    case AC_STATE_IDLE:
        return "IDLE";
    case AC_STATE_PLAYING:
        return "PLAYING";
    case AC_STATE_FADING_OUT:
        return "FADING_OUT";
    case AC_STATE_PAUSED:
        return "PAUSED";
    default:
        return "UNKNOWN";
    }
}

const char *ac_reason_name(AcDoneReason reason)
{
    switch (reason) {
    case AC_DONE_NONE:
        return "NONE";
    case AC_DONE_CLIP_END:
        return "CLIP_END";
    case AC_DONE_STOPPED:
        return "STOPPED";
    case AC_DONE_FADE_OUT:
        return "FADE_OUT";
    case AC_DONE_EARLY_END:
        return "EARLY_END";
    case AC_DONE_SKIPPED:
        return "SKIPPED";
    default:
        return "UNKNOWN";
    }
}

const char *ac_error_name(AcError error)
{
    switch (error) {
    case AC_OK:
        return "AC_OK";
    case AC_ERR_INVALID:
        return "AC_ERR_INVALID";
    case AC_ERR_CAPACITY:
        return "AC_ERR_CAPACITY";
    case AC_ERR_CHANNEL:
        return "AC_ERR_CHANNEL";
    case AC_ERR_CHANNEL_BUSY:
        return "AC_ERR_CHANNEL_BUSY";
    case AC_ERR_MISSING_CLIP:
        return "AC_ERR_MISSING_CLIP";
    case AC_ERR_DUPLICATE_CLIP:
        return "AC_ERR_DUPLICATE_CLIP";
    case AC_ERR_STALE_CALLBACK:
        return "AC_ERR_STALE_CALLBACK";
    case AC_ERR_NOT_ACTIVE:
        return "AC_ERR_NOT_ACTIVE";
    case AC_ERR_BAD_CURSOR:
        return "AC_ERR_BAD_CURSOR";
    default:
        return "AC_ERR_UNKNOWN";
    }
}
