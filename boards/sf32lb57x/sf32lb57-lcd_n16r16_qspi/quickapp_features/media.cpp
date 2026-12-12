// SPDX-License-Identifier: Apache-2.0

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "app_path.h"
#include "sf57_audio.h"
#include "sf57_qa_audio.h"
#include "sf57_record.h"

namespace {

constexpr char kUri[] = "internal://cache/record.wav";
constexpr int kMaxDuration = 60000;

struct Callbacks {
    FtCallbackId success;
    FtCallbackId fail;
    FtCallbackId complete;
};

struct Job {
    uv_work_t work;
    sf57_qa_audio_s audio;
    FeatureInstanceHandle feature;
    char* path;
    Callbacks callbacks;
    unsigned int duration; // Zero for playback.
    unsigned int volume;
    int result;
};

struct Session {
    Job* active;
    char* source;
    double volume;
    FtCallbackId play;
    FtCallbackId stop;
    FtCallbackId ended;
    FtCallbackId error;
};

// Reserve the device before queueing work. Two requests may otherwise
// succeed on a single-worker pool even when issued at the same time.
unsigned int reserved;

bool reserve()
{
    return __atomic_exchange_n(&reserved, 1, __ATOMIC_ACQUIRE) == 0;
}

void release()
{
    __atomic_store_n(&reserved, 0, __ATOMIC_RELEASE);
}

Session* session(FeatureInstanceHandle feature)
{
    return static_cast<Session*>(FeatureGetObjectData(feature));
}

void attach(FeatureInstanceHandle feature)
{
    if (!session(feature)) {
        auto* state = static_cast<Session*>(calloc(1, sizeof(Session)));
        if (state) {
            state->volume = 0.2;
            FeatureSetObjectData(feature, state);
        }
    }
}

void detach(FeatureInstanceHandle feature)
{
    Session* state = session(feature);
    if (!state) {
        return;
    }
    if (state->active) {
        sf57_qa_cancel(&state->active->audio);
        uv_cancel(reinterpret_cast<uv_req_t*>(&state->active->work));
    }
    FeatureSetObjectData(feature, nullptr);
    free(state->source);
    free(state);
}

// Use system.file's package boundary, including its validation of every
// path component. The recorder never takes a caller-specified destination.
char* nativePath(FeatureInstanceHandle feature, const char* uri, bool playback)
{
    const char* name = FeatureGetPackageName(FeatureGetProtoHandle(feature));
    return app_file_path(name, uri, playback);
}

bool isSource(const char* uri)
{
    constexpr char files[] = "internal://files/";
    if (!uri || (*uri != '/' && strcmp(uri, kUri) && strncmp(uri, files, sizeof(files) - 1))) {
        return false;
    }
    const char* ext = strrchr(uri, '.');
    return ext && !strcmp(ext, ".wav") && strlen(uri) < CONFIG_PATH_MAX;
}

void finishRecording(FeatureInstanceHandle feature, Callbacks cb, int status,
    unsigned int frames = 0)
{
    if (status == 0 && cb.success > 0) {
        system_record_Recording result = { kUri, static_cast<FtInt>(frames / 16) };
        FeatureInvokeCallback(feature, cb.success, &result);
    } else if (status != 0 && cb.fail > 0) {
        const int code = status == -EBUSY ? 205 : status == -EINVAL ? 202 : 200;
        FeatureInvokeCallback(feature, cb.fail, uv_strerror(status), code);
    }
    if (!FeatureInstanceIsDetached(feature) && cb.complete > 0) {
        FeatureInvokeCallback(feature, cb.complete);
    }
    if (FeatureInstanceIsDetached(feature)) {
        return;
    }
    // A callback may have started another recording with the same JS
    // functions. The feature manager reuses their callback IDs.
    Session* state = session(feature);
    Callbacks next = state && state->active ? state->active->callbacks : Callbacks{};
    if (cb.success > 0 && cb.success != next.success) {
        FeatureRemoveCallback(feature, cb.success);
    }
    if (cb.fail > 0 && cb.fail != next.fail) {
        FeatureRemoveCallback(feature, cb.fail);
    }
    if (cb.complete > 0 && cb.complete != next.complete) {
        FeatureRemoveCallback(feature, cb.complete);
    }
}

void playError(FeatureInstanceHandle feature, Session* state, int status)
{
    if (state && state->error > 0) {
        FeatureInvokeCallback(feature, state->error, uv_strerror(status), status);
    }
}

void run(uv_work_t* work)
{
    auto* job = static_cast<Job*>(work->data);
    if (job->duration && app_check_path(job->path) != 0) {
        job->result = -EIO;
        return;
    }
    job->result = job->duration
        ? sf57_qa_record(&job->audio, job->path, job->duration)
        : sf57_qa_play(&job->audio, job->path, job->volume);
}

void done(uv_work_t* work, int status)
{
    auto* job = static_cast<Job*>(work->data);
    FeatureInstanceHandle feature = job->feature;
    Session* state = FeatureInstanceIsDetached(feature) ? nullptr : session(feature);
    release();
    if (state && state->active == job) {
        state->active = nullptr;
        int result = status ? status : job->result;
        if (job->duration) {
            finishRecording(feature, job->callbacks, result, job->audio.frames);
        } else if (result && result != -ECANCELED) {
            playError(feature, state, result);
        } else {
            FtCallbackId event = result ? state->stop : state->ended;
            if (event > 0) {
                FeatureInvokeCallback(feature, event);
            }
        }
    }
    FeatureFreeInstanceHandle(feature);
    free(job->path);
    free(job);
}

int submit(FeatureInstanceHandle feature, unsigned int duration, Callbacks callbacks)
{
    Session* state = session(feature);
    if (!state) {
        return -ENOMEM;
    }
    if (!reserve()) {
        return -EBUSY;
    }
    auto* job = static_cast<Job*>(calloc(1, sizeof(Job)));
    int status = -ENOMEM;
    if (job) {
        auto* loop = FeatureGetUVLoop(FeatureGetManagerHandleFromInstance(feature));
        status = -EINVAL;
        job->path = nativePath(feature, duration ? kUri : state->source, !duration);
        if (loop && job->path) {
            job->work.data = job;
            job->feature = FeatureDupInstanceHandle(feature);
            job->duration = duration;
            job->callbacks = callbacks;
            job->volume = static_cast<unsigned int>(state->volume * 100 + 0.5);
            status = uv_queue_work(loop, &job->work, run, done);
            if (!status) {
                state->active = job;
                return 0;
            }
            FeatureFreeInstanceHandle(job->feature);
        }
        free(job->path);
        free(job);
    }
    release();
    return status;
}

void stop(FeatureInstanceHandle feature)
{
    Session* state = session(feature);
    if (state && state->active) {
        sf57_qa_stop(&state->active->audio);
    }
}

void setListener(FeatureInstanceHandle feature, FtCallbackId Session::*member, FtCallbackId id)
{
    Session* state = session(feature);
    if (state && state->*member != id) {
        if (state->*member > 0) {
            FeatureRemoveCallback(feature, state->*member);
        }
        state->*member = id;
    }
}

} // namespace

void system_record_onRegister(const char*) {}
void system_record_onCreate(FeatureRuntimeContext, FeatureProtoHandle) {}
void system_record_onRequired(FeatureRuntimeContext, FeatureInstanceHandle h) { attach(h); }
void system_record_onDetached(FeatureRuntimeContext, FeatureInstanceHandle h) { detach(h); }
void system_record_onDestroy(FeatureRuntimeContext, FeatureProtoHandle) {}
void system_record_onUnregister(const char*) {}

void system_record_wrap_start(FeatureInstanceHandle feature, AppendData,
    system_record_StartOptions* options)
{
    if (!options) {
        return;
    }
    Callbacks cb = { options->success, options->fail, options->complete };
    int status = -EINVAL;
    if (options->duration >= 0 && options->duration <= kMaxDuration &&
        options->sampleRate == 16000 && options->numberOfChannels == 1 &&
        options->format && !strcmp(options->format, "wav") && options->frameSize <= 0) {
        status = submit(feature, options->duration ? options->duration : kMaxDuration, cb);
    }
    if (status) {
        finishRecording(feature, cb, status);
    }
}

void system_record_wrap_stop(FeatureInstanceHandle feature, AppendData) { stop(feature); }

FtBool system_record_wrap_remove(FeatureInstanceHandle feature, AppendData)
{
    if (!reserve()) {
        return false;
    }
    char* path = nativePath(feature, kUri, false);
    bool removed = path && (unlink(path) == 0 || errno == ENOENT);
    free(path);
    release();
    return removed;
}

void system_audio_onRegister(const char*) {}
void system_audio_onCreate(FeatureRuntimeContext, FeatureProtoHandle) {}
void system_audio_onRequired(FeatureRuntimeContext, FeatureInstanceHandle h) { attach(h); }
void system_audio_onDetached(FeatureRuntimeContext, FeatureInstanceHandle h) { detach(h); }
void system_audio_onDestroy(FeatureRuntimeContext, FeatureProtoHandle) {}
void system_audio_onUnregister(const char*) {}

void system_audio_wrap_play(FeatureInstanceHandle feature, AppendData)
{
    Session* state = session(feature);
    int status = state && state->source ? submit(feature, 0, {}) : -EINVAL;
    if (status) {
        playError(feature, state, status);
    } else if (state->play > 0) {
        FeatureInvokeCallback(feature, state->play);
    }
}

void system_audio_wrap_stop(FeatureInstanceHandle feature, AppendData) { stop(feature); }

FtString system_audio_get_src(FeatureInstanceHandle feature, AppendData)
{
    Session* state = session(feature);
    const char* source = state && state->source ? state->source : "";
    size_t size = strlen(source) + 1;
    char* copy = static_cast<char*>(FeatureMalloc(size, FT_STRING));
    if (copy) {
        memcpy(copy, source, size);
    }
    return copy;
}

void system_audio_set_src(FeatureInstanceHandle feature, AppendData, FtString source)
{
    if (Session* state = session(feature)) {
        free(state->source);
        state->source = isSource(source) ? strdup(source) : nullptr;
    }
}

FtDouble system_audio_get_volume(FeatureInstanceHandle feature, AppendData)
{
    Session* state = session(feature);
    return state ? state->volume : 0;
}

void system_audio_set_volume(FeatureInstanceHandle feature, AppendData, FtDouble volume)
{
    Session* state = session(feature);
    if (state && volume >= 0 && volume <= 1) {
        state->volume = volume;
    }
}

void system_audio_set_onplay(FeatureInstanceHandle feature, AppendData, FtCallbackId id)
{
    setListener(feature, &Session::play, id);
}

void system_audio_set_onstop(FeatureInstanceHandle feature, AppendData, FtCallbackId id)
{
    setListener(feature, &Session::stop, id);
}

void system_audio_set_onended(FeatureInstanceHandle feature, AppendData, FtCallbackId id)
{
    setListener(feature, &Session::ended, id);
}

void system_audio_set_onerror(FeatureInstanceHandle feature, AppendData, FtCallbackId id)
{
    setListener(feature, &Session::error, id);
}
