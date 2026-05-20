#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

// M5Stack Stack-chan (K151 / CoreS3 main + base) configuration.
// Reuses CoreS3's audio path (AW88298 + ES7210). AUDIO_INPUT_REFERENCE
// is **false** here, not true as on m5stack-core-s3: borrowed-shell
// validation on Stack-chan showed the real microphone signal lands on
// TDM slot 0 (ch0_peak ~150-220), while slot 1 was silent (ch1_peak
// ~5). The framework's "slot 0 = reference, slot 1 = mic" assumption
// does not hold for this hardware. Switching to software_ref(common)
// is the same path that esp-vocat validated on a similar codec.

#include <driver/gpio.h>

#define AUDIO_INPUT_REFERENCE    false
// Reverted from 16 kHz back to 24 kHz on 2026-05-20: the 16 kHz attempt
// (to eliminate the input/output resamplers) made audio significantly
// worse — downlink frames went erratic (0,4,0,19...), AgoraRTC reported
// "missed" frames, and audio_input *went up* instead of down. Likely
// the AW88298 / ES7210 codec init sequence in this stack assumes 24 kHz
// (Class-D smart-PA tuning is rate-sensitive — see
// project_audio_interruption_rootcause memory). Stay at 24 kHz; CPU
// optimization will have to come from elsewhere.
#define AUDIO_INPUT_SAMPLE_RATE  24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_0
#define AUDIO_I2S_GPIO_WS GPIO_NUM_33
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_34
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_14
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_13

#define AUDIO_CODEC_I2C_SDA_PIN  GPIO_NUM_12
#define AUDIO_CODEC_I2C_SCL_PIN  GPIO_NUM_11
#define AUDIO_CODEC_AW88298_ADDR AW88298_CODEC_DEFAULT_ADDR
#define AUDIO_CODEC_ES7210_ADDR  ES7210_CODEC_DEFAULT_ADDR

#define BUILTIN_LED_GPIO        GPIO_NUM_NC
#define BOOT_BUTTON_GPIO        GPIO_NUM_0
#define VOLUME_UP_BUTTON_GPIO   GPIO_NUM_NC
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_NC

#define DISPLAY_SDA_PIN GPIO_NUM_NC
#define DISPLAY_SCL_PIN GPIO_NUM_NC
#define DISPLAY_WIDTH   320
#define DISPLAY_HEIGHT  240
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false
#define DISPLAY_SWAP_XY false

#define DISPLAY_OFFSET_X  0
#define DISPLAY_OFFSET_Y  0

#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_NC
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT true



/* Camera pins */
#define CAMERA_PIN_PWDN GPIO_NUM_NC
#define CAMERA_PIN_RESET GPIO_NUM_NC
#define CAMERA_PIN_XCLK  GPIO_NUM_NC // 像素时钟 (固定由 20MHz 外部晶振输入) 
#define CAMERA_PIN_SIOD GPIO_NUM_NC  // 串行时钟 Using existing I2C port
#define CAMERA_PIN_SIOC GPIO_NUM_NC  // 串行时钟 Using existing I2C port
#define CAMERA_PIN_D0 GPIO_NUM_39
#define CAMERA_PIN_D1 GPIO_NUM_40
#define CAMERA_PIN_D2 GPIO_NUM_41
#define CAMERA_PIN_D3 GPIO_NUM_42
#define CAMERA_PIN_D4 GPIO_NUM_15
#define CAMERA_PIN_D5 GPIO_NUM_16
#define CAMERA_PIN_D6 GPIO_NUM_48
#define CAMERA_PIN_D7 GPIO_NUM_47
#define CAMERA_PIN_VSYNC GPIO_NUM_46
#define CAMERA_PIN_HREF GPIO_NUM_38
#define CAMERA_PIN_PCLK GPIO_NUM_45

#define XCLK_FREQ_HZ 20000000

// Stack-chan base — SCS0009 servo bus
#define STACKCHAN_SCS_UART_PORT  UART_NUM_1
#define STACKCHAN_SCS_TX_GPIO    GPIO_NUM_6
#define STACKCHAN_SCS_RX_GPIO    GPIO_NUM_7
#define STACKCHAN_SCS_BAUD       1000000

#define STACKCHAN_SERVO_ID_X     1
#define STACKCHAN_SERVO_ID_Y     2

// Factory zero positions from m5stack/StackChan hal_servo.cpp.
// Raw range is 0..1000 (software-limited; protocol allows 0..1023).
#define STACKCHAN_SERVO_X_CENTER 460
#define STACKCHAN_SERVO_Y_CENTER 620

// PY32IOExpander pins
#define STACKCHAN_PY32_VM_EN_PIN 0
#define STACKCHAN_PY32_RGB_PIN   13
#define STACKCHAN_RGB_LED_COUNT  12

#endif // _BOARD_CONFIG_H_
