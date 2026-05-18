#include "cores3_audio_codec.h"

#include <cstdlib>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <driver/i2c_master.h>
#include <driver/i2s_tdm.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "CoreS3AudioCodec"

CoreS3AudioCodec::CoreS3AudioCodec(void* i2c_master_handle, int input_sample_rate, int output_sample_rate,
    gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din,
    uint8_t aw88298_addr, uint8_t es7210_addr, bool input_reference) {
    duplex_ = true; // 是否双工
    input_reference_ = input_reference; // 是否使用参考输入，实现回声消除
    input_channels_ = input_reference_ ? 2 : 1; // 输入通道数
    input_sample_rate_ = input_sample_rate;
    output_sample_rate_ = output_sample_rate;
    // Stack-chan mic gain: 30 dB, matching upstream m5stack-core-s3 and VoCat.
    // We previously ran 36 dB (2026-05-14 pickup-distance pass) to extend
    // conversational range, but +6 dB doubled the AEC residual reaching the
    // cloud Sentino VAD and made false-trigger barge-in worse at output_volume
    // 75. Returning to factory parity halves the residual; user accepts a
    // shorter pickup distance (~30-50 cm) as the trade. If pickup feels too
    // short, bump in +2 dB steps and watch for barge-in regressions.
    //
    // Stack-chan output volume: 75 is the AW88298 hardware ceiling for clean
    // duplex on this board. Background: AW88298 has two operating modes that
    // both lose. With Smart Boost ON, the DC-DC converter's switching EMI
    // couples into I2S/MCU clocking and causes periodic "音截断了一下" audio
    // artifacts. With Smart Boost OFF (init default REG61=0x0673), Class-D
    // saturates against PVDD ~5V above vol ~75 — AEC residual spikes >25k on
    // int16 → cloud Sentino sees real energy → barge-in cuts TTS. Vol 75 sits
    // just below the saturation knee with boost off. The VoCat reference
    // board (ES8311 + GPIO PA — no boost converter, no Class-D saturation at
    // this SPL) runs the same upstream firmware smoothly at higher loudness;
    // that path is not available on Stack-chan without changing hardware.
    // Default is only honoured on fresh flash (no "audio/output_volume" NVS
    // key); AudioCodec::Start() reads the stored value on provisioned units,
    // so EnableOutput() below also re-clamps to 75 to defeat older NVS values.
    input_gain_ = 30;
    output_volume_ = 75;

    CreateDuplexChannels(mclk, bclk, ws, dout, din);

    // Do initialize of related interface: data_if, ctrl_if and gpio_if
    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_handle_,
        .tx_handle = tx_handle_,
    };
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    assert(data_if_ != NULL);

    // Audio Output(Speaker)
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = (i2c_port_t)1,
        .addr = aw88298_addr,
        .bus_handle = i2c_master_handle,
    };
    out_ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    assert(out_ctrl_if_ != NULL);

    gpio_if_ = audio_codec_new_gpio();
    assert(gpio_if_ != NULL);

    aw88298_codec_cfg_t aw88298_cfg = {};
    aw88298_cfg.ctrl_if = out_ctrl_if_;
    aw88298_cfg.gpio_if = gpio_if_;
    aw88298_cfg.reset_pin = GPIO_NUM_NC;
    aw88298_cfg.hw_gain.pa_voltage = 5.0;
    aw88298_cfg.hw_gain.codec_dac_voltage = 3.3;
    aw88298_cfg.hw_gain.pa_gain = 1;
    out_codec_if_ = aw88298_codec_new(&aw88298_cfg);
    assert(out_codec_if_ != NULL);

    // Smart Boost stays disabled (REG61 keeps the init default 0x0673). The
    // boost converter raises Class-D headroom for loud output, but its DC-DC
    // switching couples EMI into I2S/MCU clocking on this board and causes
    // audible periodic "音截断了一下" artifacts (see header comment on the
    // AW88298 trade-off). If a future demo decides loudness > smoothness, the
    // re-enable is one register write:
    //     out_codec_if_->set_reg(out_codec_if_, 0x61, 0x6673);
    // Accept the EMI choppy as the cost.

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = out_codec_if_,
        .data_if = data_if_,
    };
    output_dev_ = esp_codec_dev_new(&dev_cfg);
    assert(output_dev_ != NULL);

    // Audio Input(Microphone)
    i2c_cfg.addr = es7210_addr;
    in_ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    assert(in_ctrl_if_ != NULL);

    es7210_codec_cfg_t es7210_cfg = {};
    es7210_cfg.ctrl_if = in_ctrl_if_;
    // [STACKCHAN_MIC_DIAG] All 4 ES7210 channels enabled so the one-shot
    // 4-channel scan in EnableInput can locate the second physical
    // microphone the M5 K151 spec advertises. A prior validation found
    // signal on TDM slot 0 only, but tested only slots 0 and 1; the K151
    // adds a second mic in the head whose ES7210 channel was never
    // confirmed. After diagnosis we revert to a focused mask matching
    // the actual mic wiring.
    es7210_cfg.mic_selected = (es7210_input_mics_t)(
        ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4);
    in_codec_if_ = es7210_codec_new(&es7210_cfg);
    assert(in_codec_if_ != NULL);

    dev_cfg.dev_type = ESP_CODEC_DEV_TYPE_IN;
    dev_cfg.codec_if = in_codec_if_;
    input_dev_ = esp_codec_dev_new(&dev_cfg);
    assert(input_dev_ != NULL);

    ESP_LOGI(TAG, "CoreS3AudioCodec initialized");
}

CoreS3AudioCodec::~CoreS3AudioCodec() {
    ESP_ERROR_CHECK(esp_codec_dev_close(output_dev_));
    esp_codec_dev_delete(output_dev_);
    ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
    esp_codec_dev_delete(input_dev_);

    audio_codec_delete_codec_if(in_codec_if_);
    audio_codec_delete_ctrl_if(in_ctrl_if_);
    audio_codec_delete_codec_if(out_codec_if_);
    audio_codec_delete_ctrl_if(out_ctrl_if_);
    audio_codec_delete_gpio_if(gpio_if_);
    audio_codec_delete_data_if(data_if_);
}

void CoreS3AudioCodec::CreateDuplexChannels(gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din) {
    assert(input_sample_rate_ == output_sample_rate_);

    ESP_LOGI(TAG, "Audio IOs: mclk: %d, bclk: %d, ws: %d, dout: %d, din: %d", mclk, bclk, ws, dout, din);

    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = AUDIO_CODEC_DMA_DESC_NUM,
        .dma_frame_num = AUDIO_CODEC_DMA_FRAME_NUM,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .intr_priority = 0,
    };
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &tx_handle_, &rx_handle_));

    i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = (uint32_t)output_sample_rate_,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .ext_clk_freq_hz = 0,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256
        },
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = I2S_STD_SLOT_BOTH,
            .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
            .ws_pol = false,
            .bit_shift = true,
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false
        },
        .gpio_cfg = {
            .mclk = mclk,
            .bclk = bclk,
            .ws = ws,
            .dout = dout,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false
            }
        }
    };

    i2s_tdm_config_t tdm_cfg = {
        .clk_cfg = {
            .sample_rate_hz = (uint32_t)input_sample_rate_,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .ext_clk_freq_hz = 0,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
            .bclk_div = 8,
        },
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = i2s_tdm_slot_mask_t(I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
            .ws_width = I2S_TDM_AUTO_WS_WIDTH,
            .ws_pol = false,
            .bit_shift = true,
            .left_align = false,
            .big_endian = false,
            .bit_order_lsb = false,
            .skip_mask = false,
            .total_slot = I2S_TDM_AUTO_SLOT_NUM
        },
        .gpio_cfg = {
            .mclk = mclk,
            .bclk = bclk,
            .ws = ws,
            .dout = I2S_GPIO_UNUSED,
            .din = din,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false
            }
        }
    };

    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_handle_, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_init_tdm_mode(rx_handle_, &tdm_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_handle_));
    ESP_ERROR_CHECK(i2s_channel_enable(rx_handle_));
    ESP_LOGI(TAG, "Duplex channels created");
}

void CoreS3AudioCodec::SetOutputVolume(int volume) {
    ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(output_dev_, volume));
    AudioCodec::SetOutputVolume(volume);
}

void CoreS3AudioCodec::EnableInput(bool enable) {
    if (enable == input_enabled_) {
        return;
    }
    if (enable) {
        // [STACKCHAN_MIC_DIAG] One-shot 4-channel TDM scan to locate physical
        // mic wiring. Opens all 4 ES7210 slots, reads ~1 s of audio per phase,
        // logs per-channel peak, then closes. Then falls through to the normal
        // production open below. Phases are timed (~5 s each) so the operator
        // can tap each physical mic on cue while watching the serial log.
        static bool diag_done = false;
        if (!diag_done) {
            diag_done = true;
            esp_codec_dev_sample_info_t diag_fs = {
                .bits_per_sample = 16,
                .channel = 4,
                .channel_mask = 0,  // all channels
                .sample_rate = (uint32_t)output_sample_rate_,
                .mclk_multiple = 0,
            };
            if (esp_codec_dev_open(input_dev_, &diag_fs) == ESP_CODEC_DEV_OK) {
                ESP_ERROR_CHECK(esp_codec_dev_set_in_channel_gain(input_dev_,
                    ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1) |
                    ESP_CODEC_DEV_MAKE_CHANNEL_MASK(2) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(3),
                    input_gain_));
                constexpr int kDiagFrames = 1024;  // ~42 ms at 24 kHz
                constexpr int kPhaseIters = 24;     // ~1 s per phase
                const size_t kDiagBufBytes = sizeof(int16_t) * kDiagFrames * 4;
                int16_t* buf = static_cast<int16_t*>(heap_caps_malloc(kDiagBufBytes, MALLOC_CAP_8BIT));
                if (buf == nullptr) {
                    ESP_LOGW(TAG, "[MIC-DIAG] heap_caps_malloc failed; skipping scan.");
                } else {
                    const char* phase_labels[] = {
                        "1/4 quiet (ambient floor)",
                        "2/4 tap front mic on Stack-chan body",
                        "3/4 tap second mic on Stack-chan head/back",
                        "4/4 speak to confirm + (if AI talks now) see ref",
                    };
                    ESP_LOGI(TAG, "[MIC-DIAG] 4-channel scan starting. 4 phases x ~1 s each.");
                    for (int phase = 0; phase < 4; ++phase) {
                        ESP_LOGI(TAG, "[MIC-DIAG] Phase %s — start NOW", phase_labels[phase]);
                        vTaskDelay(pdMS_TO_TICKS(500));  // give operator a moment
                        int16_t peak[4] = {0};
                        for (int iter = 0; iter < kPhaseIters; ++iter) {
                            if (esp_codec_dev_read(input_dev_, buf, kDiagBufBytes) != ESP_CODEC_DEV_OK) {
                                continue;
                            }
                            for (int i = 0; i < kDiagFrames; ++i) {
                                for (int ch = 0; ch < 4; ++ch) {
                                    int16_t v = static_cast<int16_t>(std::abs(buf[i * 4 + ch]));
                                    if (v > peak[ch]) peak[ch] = v;
                                }
                            }
                        }
                        ESP_LOGI(TAG, "[MIC-DIAG] Phase %d peaks: ch0=%d ch1=%d ch2=%d ch3=%d",
                            phase + 1, peak[0], peak[1], peak[2], peak[3]);
                    }
                    free(buf);
                    ESP_LOGI(TAG, "[MIC-DIAG] Scan complete. Closing diag handle, opening production.");
                }
                ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
            } else {
                ESP_LOGW(TAG, "[MIC-DIAG] 4-channel open failed; falling back to production 2-channel.");
            }
        }

        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16,
            .channel = 2,
            .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
            .sample_rate = (uint32_t)output_sample_rate_,
            .mclk_multiple = 0,
        };
        if (input_reference_) {
            fs.channel_mask |= ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1);
        }
        ESP_ERROR_CHECK(esp_codec_dev_open(input_dev_, &fs));
        ESP_ERROR_CHECK(esp_codec_dev_set_in_channel_gain(input_dev_, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), input_gain_));
        ESP_LOGI(TAG, "Mic gain applied: %.1f dB", input_gain_);
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
    }
    AudioCodec::EnableInput(enable);
}

void CoreS3AudioCodec::EnableOutput(bool enable) {
    if (enable == output_enabled_) {
        return;
    }
    if (enable) {
        // Play 16bit 1 channel
        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16,
            .channel = 1,
            .channel_mask = 0,
            .sample_rate = (uint32_t)output_sample_rate_,
            .mclk_multiple = 0,
        };
        ESP_ERROR_CHECK(esp_codec_dev_open(output_dev_, &fs));
        // Re-clamp output_volume_ to defeat any older NVS-stored value above 75.
        // See constructor for the AW88298 trade-off rationale.
        output_volume_ = 75;
        ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(output_dev_, output_volume_));
        ESP_LOGI(TAG, "Output volume applied: %d / 100 (AW88298 ceiling — see constructor)", output_volume_);
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_close(output_dev_));
    }
    AudioCodec::EnableOutput(enable);
}

int CoreS3AudioCodec::Read(int16_t* dest, int samples) {
    if (input_enabled_) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_read(input_dev_, (void*)dest, samples * sizeof(int16_t)));
    }
    return samples;
}

int CoreS3AudioCodec::Write(const int16_t* data, int samples) {
    if (output_enabled_) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_write(output_dev_, (void*)data, samples * sizeof(int16_t)));
    }
    return samples;
}
