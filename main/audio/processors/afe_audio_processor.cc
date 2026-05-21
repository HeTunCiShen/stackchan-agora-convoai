#include "afe_audio_processor.h"
#include "sdkconfig.h"
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <algorithm>
#include <cstring>

#define PROCESSOR_RUNNING 0x01

#define TAG "AfeAudioProcessor"

namespace {

constexpr bool kAfeNeedsModelList =
#if CONFIG_SR_NSN_NSNET2 || CONFIG_SR_VADN_VADNET1_MEDIUM
    true;
#else
    false;
#endif

}  // namespace

AfeAudioProcessor::AfeAudioProcessor()
    : afe_data_(nullptr) {
    event_group_ = xEventGroupCreate();
}

bool AfeAudioProcessor::Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) {
    if (initialized_) {
        ESP_LOGI(TAG, "AFE audio processor already initialized");
        return true;
    }
    codec_ = codec;
    frame_samples_ = frame_duration_ms * 16000 / 1000;

    // Pre-allocate output buffer capacity
    output_buffer_.reserve(frame_samples_);

    const std::string input_format = codec_->GetAfeInputFormat();
    const int ref_num = codec_->has_aec_reference() ? 1 : 0;

    srmodel_list_t* models = models_list;
    if (models == nullptr && kAfeNeedsModelList) {
        models = esp_srmodel_init("model");
        if (models == nullptr) {
            ESP_LOGE(TAG, "Failed to load required AFE speech models");
            return false;
        }
    }
    if (models == nullptr) {
        ESP_LOGI(TAG, "AFE will use built-in WebRTC AEC/NS/VAD without packaged srmodels");
    }

    char* ns_model_name = models != nullptr ? esp_srmodel_filter(models, ESP_NSNET_PREFIX, NULL) : nullptr;
    char* vad_model_name = models != nullptr ? esp_srmodel_filter(models, ESP_VADN_PREFIX, NULL) : nullptr;

#if CONFIG_SR_NSN_NSNET2
    if (ns_model_name == nullptr) {
        ESP_LOGE(TAG, "NSNET2 is enabled but no NS model is available");
        return false;
    }
#endif

#if CONFIG_SR_VADN_VADNET1_MEDIUM
    if (vad_model_name == nullptr) {
        ESP_LOGE(TAG, "VADNET1 medium is enabled but no VAD model is available");
        return false;
    }
#endif
    
    // Tried AFE_MODE_LOW_COST + AEC_MODE_VOIP_LOW_COST + AFE_NS_MODE_WEBRTC on
    // 2026-05-20 to cut Core 1 CPU. Reverted — LOW_COST internally invokes
    // a Speex resampler (backtrace into elevoc_resampler_process_interleaved_int)
    // that costs MORE than the HIGH_PERF FIR. Symptoms: audio_input went 33 → 36 %,
    // popping sounds, downlink frames dwindled (22 → 9 over a few seconds).
    // Stay on HIGH_PERF until we find another knob.
    afe_config_t* afe_config = afe_config_init(input_format.c_str(), models, AFE_TYPE_VC, AFE_MODE_HIGH_PERF);
    if (afe_config == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate AFE config");
        return false;
    }
    afe_config->aec_mode = AEC_MODE_VOIP_HIGH_PERF;
    afe_config->vad_mode = VAD_MODE_0;
    afe_config->vad_min_noise_ms = 100;
    if (vad_model_name != nullptr) {
        afe_config->vad_model_name = vad_model_name;
    }

    if (ns_model_name != nullptr) {
        afe_config->ns_init = true;
        afe_config->ns_model_name = ns_model_name;
        afe_config->afe_ns_mode = AFE_NS_MODE_NET;
    } else {
        afe_config->ns_init = false;
    }

    afe_config->agc_init = false;
    afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

    afe_config->aec_init = codec_->has_aec_reference();
    afe_config->vad_init = true;

    afe_iface_ = esp_afe_handle_from_config(afe_config);
    if (afe_iface_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create AFE interface");
        afe_config_free(afe_config);
        return false;
    }
    afe_data_ = afe_iface_->create_from_config(afe_config);
    afe_config_free(afe_config);
    if (afe_data_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create AFE data handle");
        afe_iface_ = nullptr;
        return false;
    }

    const auto feed_size = afe_iface_->get_feed_chunksize(afe_data_);
    const auto fetch_size = afe_iface_->get_fetch_chunksize(afe_data_);
    ESP_LOGI(TAG, "AFE initialized, feed size: %u fetch size: %u input_format=%s ref=%d",
        static_cast<unsigned>(feed_size), static_cast<unsigned>(fetch_size), input_format.c_str(), ref_num);

    const size_t task_stack_depth = 8192;
    if (processor_task_stack_ == nullptr) {
        processor_task_stack_ = static_cast<StackType_t*>(
            heap_caps_malloc(task_stack_depth * sizeof(StackType_t), MALLOC_CAP_SPIRAM));
    }
    if (processor_task_buffer_ == nullptr) {
        processor_task_buffer_ = static_cast<StaticTask_t*>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL));
    }
    if (processor_task_stack_ == nullptr || processor_task_buffer_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate AFE task memory, free internal=%u free psram=%u",
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
        if (processor_task_buffer_ != nullptr) {
            heap_caps_free(processor_task_buffer_);
            processor_task_buffer_ = nullptr;
        }
        if (processor_task_stack_ != nullptr) {
            heap_caps_free(processor_task_stack_);
            processor_task_stack_ = nullptr;
        }
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
        afe_iface_ = nullptr;
        return false;
    }

    processor_task_handle_ = xTaskCreateStaticPinnedToCore([](void* arg) {
        auto this_ = (AfeAudioProcessor*)arg;
        this_->AudioProcessorTask();
        vTaskDelete(NULL);
    }, "audio_communication", task_stack_depth, this, 4, processor_task_stack_, processor_task_buffer_, 1);
    if (processor_task_handle_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create AFE processor task, free internal=%u free psram=%u",
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
            static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
        afe_iface_ = nullptr;
        return false;
    }

    // 2026-05-20: separate AEC-feed task on Core 0. Depth 2 (not 8) — AEC
    // residual goes up sharply when the queue backs up because the mic
    // frames are processed late while reference data is still fed in real
    // time on the agora thread, so mic/ref drift apart. Capping at 2 frames
    // = 20 ms max drift; if the consumer can't keep up we'd rather drop
    // the producer's frame (one-shot AEC miss, recovers in 10 ms) than
    // accumulate alignment error that breaks AEC for seconds.
    constexpr size_t kFeedQueueDepth = 2;
    feed_queue_ = xQueueCreate(kFeedQueueDepth, sizeof(std::vector<int16_t>*));
    if (feed_queue_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create AFE feed queue");
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
        afe_iface_ = nullptr;
        return false;
    }

    // 8192 words = 32 KB. Initial attempt of 4096 words overflowed inside
    // afe_iface_->feed → AEC FIR (which is also why AudioProcessorTask sits
    // at the same depth). FIR kernels stack large temporaries.
    constexpr size_t kFeedTaskStackDepth = 8192;
    if (feed_task_stack_ == nullptr) {
        feed_task_stack_ = static_cast<StackType_t*>(
            heap_caps_malloc(kFeedTaskStackDepth * sizeof(StackType_t), MALLOC_CAP_SPIRAM));
    }
    if (feed_task_buffer_ == nullptr) {
        feed_task_buffer_ = static_cast<StaticTask_t*>(
            heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL));
    }
    if (feed_task_stack_ == nullptr || feed_task_buffer_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate AFE feed-task memory");
        if (feed_task_buffer_ != nullptr) {
            heap_caps_free(feed_task_buffer_);
            feed_task_buffer_ = nullptr;
        }
        if (feed_task_stack_ != nullptr) {
            heap_caps_free(feed_task_stack_);
            feed_task_stack_ = nullptr;
        }
        vQueueDelete(feed_queue_);
        feed_queue_ = nullptr;
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
        afe_iface_ = nullptr;
        return false;
    }
    // Priority 5 — equal to gfx_core, so they time-share Core 0 round-robin.
    // Earlier this branch ran afe_feed at prio 6 (preempting gfx_core) to
    // keep mic/ref alignment tight, but that left gfx_core at <2 % CPU and
    // froze the UI during conversation. With mic_gain dropped to 24 dB
    // (commit b98d05a) the AEC FIR no longer has to deal with clipped input,
    // and the adaptive filter has enough headroom to absorb the ~10-20 ms
    // jitter from a queue-depth-0/1/2 fluctuation. Empirically: at prio 5,
    // gfx_core gets ~14-16 % and animation runs smooth; AEC residual is
    // similar to prio 6 (occasional 8-22 k bursts, otherwise <1 k).
    feed_task_handle_ = xTaskCreateStaticPinnedToCore([](void* arg) {
        auto this_ = (AfeAudioProcessor*)arg;
        this_->FeedTask();
    }, "afe_feed", kFeedTaskStackDepth, this, 5, feed_task_stack_, feed_task_buffer_, 0);
    if (feed_task_handle_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create AFE feed task");
        heap_caps_free(feed_task_buffer_);
        feed_task_buffer_ = nullptr;
        heap_caps_free(feed_task_stack_);
        feed_task_stack_ = nullptr;
        vQueueDelete(feed_queue_);
        feed_queue_ = nullptr;
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
        afe_iface_ = nullptr;
        return false;
    }

    initialized_ = true;
    ESP_LOGI(TAG, "AFE processor + feed tasks created (feed task pinned Core 0)");
    return true;
}

AfeAudioProcessor::~AfeAudioProcessor() {
    // Tell FeedTask to exit cleanly: push a nullptr sentinel + drain.
    if (feed_queue_ != nullptr) {
        std::vector<int16_t>* sentinel = nullptr;
        xQueueSend(feed_queue_, &sentinel, 0);
        // Give the task a chance to consume the sentinel and exit
        if (feed_task_handle_ != nullptr) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        // Drain anything still queued
        std::vector<int16_t>* frame = nullptr;
        while (xQueueReceive(feed_queue_, &frame, 0) == pdTRUE) {
            if (frame != nullptr) {
                delete frame;
            }
        }
        vQueueDelete(feed_queue_);
        feed_queue_ = nullptr;
    }
    if (afe_data_ != nullptr) {
        afe_iface_->destroy(afe_data_);
    }
    if (processor_task_buffer_ != nullptr) {
        heap_caps_free(processor_task_buffer_);
    }
    if (processor_task_stack_ != nullptr) {
        heap_caps_free(processor_task_stack_);
    }
    if (feed_task_buffer_ != nullptr) {
        heap_caps_free(feed_task_buffer_);
    }
    if (feed_task_stack_ != nullptr) {
        heap_caps_free(feed_task_stack_);
    }
    vEventGroupDelete(event_group_);
}

size_t AfeAudioProcessor::GetFeedSize() {
    if (afe_data_ == nullptr) {
        return 0;
    }
    return afe_iface_->get_feed_chunksize(afe_data_);
}

void AfeAudioProcessor::Feed(std::vector<int16_t>&& data) {
    // 2026-05-20: this is now the *producer* side. Just hand the frame off to
    // the feed_queue_ and return immediately so the calling task (audio_input
    // on Core 1) is not blocked by AEC FIR processing. The actual heavy work
    // (input_buffer_.insert + afe_iface_->feed) runs in FeedTask on Core 0.
    if (afe_data_ == nullptr || data.empty() || feed_queue_ == nullptr) {
        return;
    }
    if (!IsRunning()) {
        return;
    }
    auto* frame = new (std::nothrow) std::vector<int16_t>(std::move(data));
    if (frame == nullptr) {
        return;
    }
    if (xQueueSend(feed_queue_, &frame, 0) != pdTRUE) {
        // Queue full -- back-pressuring audio_input would stall I2S DMA, so
        // we drop instead. Rare under steady-state; transient drops show up
        // as a brief uncancelled-echo blip rather than a glitch.
        delete frame;
    }
}

void AfeAudioProcessor::FeedSync(std::vector<int16_t>&& data) {
    if (afe_data_ == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    if (!IsRunning()) {
        return;
    }
    input_buffer_.insert(input_buffer_.end(), data.begin(), data.end());
    const size_t feed_size = afe_iface_->get_feed_chunksize(afe_data_);
    if (codec_->using_software_input_reference()) {
        FeedSoftwareReferenceFramesLocked(feed_size);
    } else {
        FeedHardwareInputFramesLocked(feed_size);
    }
}

void AfeAudioProcessor::FeedTask() {
    while (true) {
        std::vector<int16_t>* frame = nullptr;
        if (xQueueReceive(feed_queue_, &frame, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (frame == nullptr) {
            // Sentinel used during shutdown.
            break;
        }
        FeedSync(std::move(*frame));
        delete frame;
    }
    vTaskDelete(NULL);
}

void AfeAudioProcessor::FeedReference(std::vector<int16_t>&& data) {
    if (afe_data_ == nullptr || !codec_->using_software_input_reference() || data.empty()) {
        return;
    }

    // Uses reference_buffer_mutex_ (NOT input_buffer_mutex_) so the agora
    // downlink thread is not blocked while FeedTask holds input_buffer_mutex_
    // for AEC FIR processing on Core 0.
    std::lock_guard<std::mutex> lock(reference_buffer_mutex_);
    if (!IsRunning()) {
        return;
    }

    reference_buffer_.insert(reference_buffer_.end(), data.begin(), data.end());
    const size_t feed_size = afe_iface_->get_feed_chunksize(afe_data_);
    // 2026-05-20: was feed_size * 20 (~320ms). With Agora downlink bursting at
    // session start, ref_buf saturated at 5120 and stayed there — pairing AEC
    // FIR with reference tap'd ~300ms before current mic, far beyond AFE_TYPE_VC
    // filter budget. Capping to feed_size * 10 (~160ms) keeps the physical lag
    // between ref[0] and mic[0] within filter-trackable range while not pinning
    // the buffer to the cap (which made trim memmoves happen on every Agora
    // downlink callback and correlated with new local-audio-truncation symptom
    // at feed_size * 6).
    const size_t max_reference_samples = feed_size * 10;
    if (reference_buffer_.size() > max_reference_samples) {
        reference_buffer_.erase(reference_buffer_.begin(),
            reference_buffer_.begin() + (reference_buffer_.size() - max_reference_samples));
    }
}

void AfeAudioProcessor::Start() {
    xEventGroupSetBits(event_group_, PROCESSOR_RUNNING);
}

void AfeAudioProcessor::Stop() {
    xEventGroupClearBits(event_group_, PROCESSOR_RUNNING);

    // Drain any frames still queued for the feed task before we wipe the
    // input buffer; otherwise the FeedTask wakes up after Stop() and
    // happily insert()s post-reset state into AFE.
    if (feed_queue_ != nullptr) {
        std::vector<int16_t>* frame = nullptr;
        while (xQueueReceive(feed_queue_, &frame, 0) == pdTRUE) {
            delete frame;
        }
    }

    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    if (afe_data_ != nullptr) {
        afe_iface_->reset_buffer(afe_data_);
    }
    input_buffer_.clear();
    // reference_buffer_ has its own mutex now (decoupled from input mutex
    // so the agora downlink path is non-blocking); grab it briefly to clear.
    {
        std::lock_guard<std::mutex> ref_lock(reference_buffer_mutex_);
        reference_buffer_.clear();
    }
}

bool AfeAudioProcessor::IsRunning() {
    return xEventGroupGetBits(event_group_) & PROCESSOR_RUNNING;
}

bool AfeAudioProcessor::WantsSpeakerReference() const {
    return codec_ != nullptr && codec_->using_software_input_reference();
}

void AfeAudioProcessor::OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) {
    output_callback_ = callback;
}

void AfeAudioProcessor::OnVadStateChange(std::function<void(bool speaking)> callback) {
    vad_state_change_callback_ = callback;
}

void AfeAudioProcessor::AudioProcessorTask() {
    if (afe_data_ == nullptr || afe_iface_ == nullptr) {
        ESP_LOGE(TAG, "AFE processor task started without initialized AFE handle");
        return;
    }
    auto fetch_size = afe_iface_->get_fetch_chunksize(afe_data_);
    auto feed_size = afe_iface_->get_feed_chunksize(afe_data_);
    ESP_LOGI(TAG, "Audio communication task started, feed size: %d fetch size: %d",
        feed_size, fetch_size);

    while (true) {
        xEventGroupWaitBits(event_group_, PROCESSOR_RUNNING, pdFALSE, pdTRUE, portMAX_DELAY);

        auto res = afe_iface_->fetch_with_delay(afe_data_, portMAX_DELAY);
        if ((xEventGroupGetBits(event_group_) & PROCESSOR_RUNNING) == 0) {
            continue;
        }
        if (res == nullptr || res->ret_value == ESP_FAIL) {
            if (res != nullptr) {
                ESP_LOGI(TAG, "Error code: %d", res->ret_value);
            }
            continue;
        }
        ++fetch_count_;

        // VAD state change
        if (vad_state_change_callback_) {
            if (res->vad_state == VAD_SPEECH && !is_speaking_) {
                is_speaking_ = true;
                vad_state_change_callback_(true);
            } else if (res->vad_state == VAD_SILENCE && is_speaking_) {
                is_speaking_ = false;
                vad_state_change_callback_(false);
            }
        }

        if (output_callback_) {
            size_t samples = res->data_size / sizeof(int16_t);
            
            // Add data to buffer
            output_buffer_.insert(output_buffer_.end(), res->data, res->data + samples);
            
            // Output complete frames when buffer has enough data
            while (output_buffer_.size() >= frame_samples_) {
                if (output_buffer_.size() == frame_samples_) {
                    // If buffer size equals frame size, move the entire buffer
                    output_callback_(std::move(output_buffer_));
                    output_buffer_.clear();
                    output_buffer_.reserve(frame_samples_);
                } else {
                    // If buffer size exceeds frame size, copy one frame and remove it
                    output_callback_(std::vector<int16_t>(output_buffer_.begin(), output_buffer_.begin() + frame_samples_));
                    output_buffer_.erase(output_buffer_.begin(), output_buffer_.begin() + frame_samples_);
                }
            }
        }
    }
}

bool AfeAudioProcessor::EnableDeviceAec(bool enable) {
    if (afe_data_ == nullptr || afe_iface_ == nullptr) {
        ESP_LOGE(TAG, "AFE is not initialized");
        return false;
    }
    if (enable) {
        if (!codec_->has_aec_reference()) {
            ESP_LOGE(TAG, "Device AEC requires a reference signal");
            return false;
        }
        afe_iface_->disable_vad(afe_data_);
        afe_iface_->enable_aec(afe_data_);
    } else {
        afe_iface_->disable_aec(afe_data_);
        afe_iface_->enable_vad(afe_data_);
    }
    return true;
}

void AfeAudioProcessor::FeedHardwareInputFramesLocked(size_t feed_size) {
    const size_t chunk_size = feed_size * codec_->input_channels();
    while (input_buffer_.size() >= chunk_size) {
        afe_iface_->feed(afe_data_, input_buffer_.data());
        input_buffer_.erase(input_buffer_.begin(), input_buffer_.begin() + chunk_size);
    }
}

void AfeAudioProcessor::FeedSoftwareReferenceFramesLocked(size_t feed_size) {
    const int near_end_channels = codec_->near_end_input_channels();
    const int afe_channels = codec_->afe_input_channels();
    const size_t mic_chunk_size = feed_size * near_end_channels;
    const size_t afe_chunk_size = feed_size * afe_channels;
    const bool ref_first = (codec_->reference_order() == AudioReferenceOrder::kReferenceBeforeNearEnd);

    // Reuse a single scratch buffer across iterations. The audio_input task
    // ran at ~50% of one core under the previous "vector(feed*afe, 0)" per
    // iteration + erase-from-front pattern (heap churn + O(n²) memmove).
    // Resizing only grows; we zero what we touch each iteration.
    if (afe_input_scratch_.size() < afe_chunk_size) {
        afe_input_scratch_.assign(afe_chunk_size, 0);
    }
    int16_t* const afe_input = afe_input_scratch_.data();

    size_t mic_consumed = 0;
    size_t ref_consumed = 0;
    // Snapshot reference data under its own lock so the AEC loop below does
    // not pin reference_buffer_mutex_ for the duration of AEC FIR work — that
    // would block FeedReference on the agora downlink thread and starve
    // the speaker output. Brief copy (typically a few KB) under the lock,
    // then drop consumed bytes after the loop.
    std::vector<int16_t> ref_local;
    {
        std::lock_guard<std::mutex> ref_lock(reference_buffer_mutex_);
        ref_local = reference_buffer_;
    }
    const size_t ref_available_total = ref_local.size();
    const int16_t* const mic_base_ptr = input_buffer_.data();
    const int16_t* const ref_base_ptr = ref_available_total ? ref_local.data() : nullptr;

    // [DIAG-AEC-PAIRING 2026-05-20] Watch ref/mic balance to confirm the cap
    // change keeps ref_buf in the AFE-trackable range. STARVED is always
    // printed; healthy heartbeat throttled to 2s to keep log volume low.
    {
        static int64_t s_last_diag_us = 0;
        const int64_t t_now_us = esp_timer_get_time();
        const size_t mic_samples_per_channel = input_buffer_.size() / near_end_channels;
        const bool starved = ref_available_total + feed_size < mic_samples_per_channel;
        const bool heartbeat = (t_now_us - s_last_diag_us) > 2000000;
        if (starved || heartbeat) {
            s_last_diag_us = t_now_us;
            ESP_LOGW(TAG, "AEC pair: mic=%u ref=%u chunk=%u%s",
                (unsigned)mic_samples_per_channel,
                (unsigned)ref_available_total,
                (unsigned)feed_size,
                starved ? " STARVED" : "");
        }
    }

    while ((input_buffer_.size() - mic_consumed) >= mic_chunk_size) {
        const int16_t* const mic_src = mic_base_ptr + mic_consumed;
        const size_t ref_available = (ref_consumed < ref_available_total)
            ? std::min(feed_size, ref_available_total - ref_consumed)
            : 0;
        const int16_t* const ref_src = ref_available ? (ref_base_ptr + ref_consumed) : nullptr;

        // Zero the scratch span used this iteration (cheaper than vector ctor).
        std::memset(afe_input, 0, afe_chunk_size * sizeof(int16_t));

        for (size_t frame = 0; frame < feed_size; ++frame) {
            const size_t mic_base = frame * near_end_channels;
            const size_t afe_base = frame * afe_channels;

            if (ref_first) {
                if (frame < ref_available) {
                    afe_input[afe_base] = ref_src[frame];
                }
                for (int channel = 0; channel < near_end_channels; ++channel) {
                    afe_input[afe_base + 1 + channel] = mic_src[mic_base + channel];
                }
            } else {
                for (int channel = 0; channel < near_end_channels; ++channel) {
                    afe_input[afe_base + channel] = mic_src[mic_base + channel];
                }
                if (frame < ref_available) {
                    afe_input[afe_base + near_end_channels] = ref_src[frame];
                }
            }
        }

        afe_iface_->feed(afe_data_, afe_input);
        mic_consumed += mic_chunk_size;
        // Mirror the original semantic: each iteration logically "consumes"
        // feed_size of reference even if we ran out (the original ::clear()).
        ref_consumed += feed_size;
    }

    // Single erase at the end — O(remaining) once, not O(n²).
    if (mic_consumed > 0) {
        input_buffer_.erase(input_buffer_.begin(), input_buffer_.begin() + mic_consumed);
    }
    if (ref_available_total > 0) {
        // Re-lock briefly to drop the consumed prefix from reference_buffer_.
        // We only erase up to what we snapshotted; any new reference that
        // arrived during the AEC loop above stays for the next call.
        std::lock_guard<std::mutex> ref_lock(reference_buffer_mutex_);
        const size_t to_drop = std::min(ref_consumed, reference_buffer_.size());
        if (to_drop > 0) {
            if (to_drop == reference_buffer_.size()) {
                reference_buffer_.clear();
            } else {
                reference_buffer_.erase(reference_buffer_.begin(),
                                        reference_buffer_.begin() + to_drop);
            }
        }
    }
}
