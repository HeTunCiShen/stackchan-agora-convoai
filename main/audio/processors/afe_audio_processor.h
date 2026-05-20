#ifndef AFE_AUDIO_PROCESSOR_H
#define AFE_AUDIO_PROCESSOR_H

#include <esp_afe_sr_models.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/event_groups.h>

#include <string>
#include <vector>
#include <functional>
#include <mutex>

#include "audio_processor.h"
#include "audio_codec.h"

class AfeAudioProcessor : public AudioProcessor {
public:
    AfeAudioProcessor();
    ~AfeAudioProcessor();

    bool Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) override;
    void Feed(std::vector<int16_t>&& data) override;
    void FeedReference(std::vector<int16_t>&& data) override;
    void Start() override;
    void Stop() override;
    bool IsRunning() override;
    bool WantsSpeakerReference() const override;
    void OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) override;
    void OnVadStateChange(std::function<void(bool speaking)> callback) override;
    size_t GetFeedSize() override;
    bool EnableDeviceAec(bool enable) override;

private:
    EventGroupHandle_t event_group_ = nullptr;
    TaskHandle_t processor_task_handle_ = nullptr;
    StaticTask_t* processor_task_buffer_ = nullptr;
    StackType_t* processor_task_stack_ = nullptr;
    // 2026-05-20 refactor: AEC/NS work moved off audio_input task. Producer
    // (audio_input on Core 1) just reads I2S and posts to feed_queue_; consumer
    // task feed_task_ runs on Core 0 and calls the actual afe_iface_->feed
    // (which is what the watchdog backtrace pinned at >60% of one core).
    // Queue holds std::vector<int16_t>* heap allocs; depth bounded so producer
    // never blocks — overflow drops the frame (rare except under transient
    // load; preferable to back-pressuring audio_input which would stall I2S DMA).
    QueueHandle_t feed_queue_ = nullptr;
    TaskHandle_t feed_task_handle_ = nullptr;
    StaticTask_t* feed_task_buffer_ = nullptr;
    StackType_t* feed_task_stack_ = nullptr;
    const esp_afe_sr_iface_t* afe_iface_ = nullptr;
    esp_afe_sr_data_t* afe_data_ = nullptr;
    std::function<void(std::vector<int16_t>&& data)> output_callback_;
    std::function<void(bool speaking)> vad_state_change_callback_;
    AudioCodec* codec_ = nullptr;
    int frame_samples_ = 0;
    bool is_speaking_ = false;
    std::vector<int16_t> input_buffer_;
    std::vector<int16_t> reference_buffer_;
    std::mutex input_buffer_mutex_;
    // Separate mutex for reference_buffer_ added 2026-05-20 with the
    // off-core AFE-feed refactor. Before the refactor both buffers were
    // protected by input_buffer_mutex_ and that was fine because the only
    // contender (FeedReference, called from the agora downlink thread)
    // ran on the same core as Feed. Now Feed runs on Core 0 while
    // FeedReference still runs on the agora thread (Core 1). Sharing one
    // mutex made FeedReference wait the full duration of AEC FIR work,
    // which stalled the bridge's downlink output completely.
    std::mutex reference_buffer_mutex_;
    std::vector<int16_t> output_buffer_;
    // Scratch buffer reused across FeedSoftwareReferenceFramesLocked
    // iterations to avoid heap alloc churn on the hot audio path.
    std::vector<int16_t> afe_input_scratch_;
    uint32_t fetch_count_ = 0;
    bool initialized_ = false;

    void AudioProcessorTask();
    void FeedTask();                                              // 2026-05-20 refactor
    void FeedSync(std::vector<int16_t>&& data);                   // Renamed body of old Feed
    void FeedHardwareInputFramesLocked(size_t feed_size);
    void FeedSoftwareReferenceFramesLocked(size_t feed_size);
};

#endif 
