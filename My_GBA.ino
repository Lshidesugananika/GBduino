/*
 * ESP32-S3 GBC Player (Sound Enabled / Final Fix)
 * peanut_gb.h 内に minigb_apu が統合されています。
 */

#include <Arduino_GFX_Library.h>
#include <SPI.h>
#include <SD.h>
#include <driver/i2s.h>

// peanut_gb.h を読み込む前に ENABLE_SOUND を定義
#define ENABLE_SOUND 1
#define PEANUT_GB_IMPLEMENTATION 
#include "peanut_gb.h" 

// --- ピン定義 ---
#define LCD_MOSI 11
#define LCD_SCK  12
#define LCD_CS   10
#define LCD_DC   2
#define LCD_RST  1
#define SD_CS    14
#define SD_MISO  13

#define RX_PIN   16 
#define TX_PIN   17 
#define SPEAKER_PIN 4 // 抵抗(100Ω~500Ω)を入れること

Arduino_DataBus *bus = new Arduino_HWSPI(
    LCD_DC, LCD_CS, LCD_SCK, LCD_MOSI, GFX_NOT_DEFINED, &SPI, true
);
Arduino_GFX *gfx = new Arduino_ILI9341(bus, LCD_RST, 3 /* Rotation */);

struct gb_s gb;
uint8_t *rom_data = NULL;
uint16_t line_buffer[160];
const uint16_t palette[4] = { 0xFFFF, 0xAD55, 0x52AA, 0x0000 };
volatile uint8_t input_state = 0xFF; 

// --- 音声処理コールバック ---
// peanut_gb.h から呼び出されます (gb_run_frame内で実行)
void audio_callback(struct gb_s *gb, const int8_t *sample_data, uint_fast16_t num_samples) {
  size_t bytes_written;
  // I2S出力 (再生待ちが発生するので、速度調整も兼ねる)
  i2s_write(I2S_NUM_0, sample_data, num_samples, &bytes_written, portMAX_DELAY);
}

// NOTE: audio_read / audio_write は peanut_gb.h 内で処理されるため不要です

// --- 描画・メモリ関数 ---
void lcd_draw_line(struct gb_s *gb, const uint8_t pixels[160], const uint_fast8_t line_index) {
  for (int x = 0; x < 160; x++) {
    line_buffer[x] = palette[pixels[x] & 0x03];
  }
  int offset_x = (320 - 160) / 2;
  int offset_y = (240 - 144) / 2;
  gfx->draw16bitRGBBitmap(offset_x, offset_y + line_index, line_buffer, 160, 1);
}

uint8_t gb_rom_read(struct gb_s *gb, const uint_fast32_t addr) {
  return rom_data[addr];
}
uint8_t gb_cart_ram_read(struct gb_s *gb, const uint_fast32_t addr) { return 0; }
void gb_cart_ram_write(struct gb_s *gb, const uint_fast32_t addr, const uint8_t val) {}
void gb_error(struct gb_s *gb, const enum gb_error_e gb_err, const uint16_t val) { }

void setup() {
  Serial.begin(115200);
  
  // I2S初期化
  i2s_config_t i2s_config = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_PDM),
    .sample_rate = 32768, 
    .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
    .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 4,
    .dma_buf_len = 512,
    .use_apll = false,
    .tx_desc_auto_clear = true,
    .fixed_mclk = 0
  };
  i2s_pin_config_t pin_config = {
    .bck_io_num = I2S_PIN_NO_CHANGE,
    .ws_io_num = I2S_PIN_NO_CHANGE,
    .data_out_num = SPEAKER_PIN,
    .data_in_num = I2S_PIN_NO_CHANGE
  };
  i2s_driver_install(I2S_NUM_0, &i2s_config, 0, NULL);
  i2s_set_pin(I2S_NUM_0, &pin_config);
  
  // ピン設定
  pinMode(RX_PIN, INPUT_PULLUP);
  Serial1.begin(115200, SERIAL_8N1, RX_PIN, TX_PIN);
  delay(500);

  SPI.begin(LCD_SCK, SD_MISO, LCD_MOSI, SD_CS);
  pinMode(LCD_CS, OUTPUT); digitalWrite(LCD_CS, HIGH);
  pinMode(SD_CS, OUTPUT);  digitalWrite(SD_CS, HIGH);

  if (!SD.begin(SD_CS, SPI, 4000000)) { Serial.println("SD Failed!"); }

  gfx->begin();
  gfx->fillScreen(0x0000); 
  
  File romFile = SD.open("/rom.gbc");
  if (!romFile) romFile = SD.open("/rom.gb");
  if (!romFile) { gfx->println("File Not Found!"); return; }

  size_t romSize = romFile.size();
  rom_data = (uint8_t*)ps_malloc(romSize); 
  if (rom_data == NULL) { gfx->println("PSRAM Error!"); while(1) delay(100); }

  romFile.read(rom_data, romSize);
  romFile.close();
  gfx->fillScreen(0x0000);

  // エミュレータ初期化
  gb_init(&gb, gb_rom_read, gb_cart_ram_read, gb_cart_ram_write, gb_error, NULL);
  gb_init_lcd(&gb, lcd_draw_line);
  // I2Sコールバックを登録
  gb_init_audio(&gb, audio_callback);
}

void loop() {
  if (Serial1.available()) {
    uint8_t temp = 0;
    while(Serial1.available()) temp = Serial1.read();
    uint8_t current_input = ~temp;

    // 同時押しキャンセル
    bool up_pressed   = !((current_input >> 6) & 1);
    bool down_pressed = !((current_input >> 7) & 1);
    if (up_pressed && down_pressed) { current_input |= (1 << 6); current_input |= (1 << 7); }
    bool right_pressed = !((current_input >> 4) & 1);
    bool left_pressed  = !((current_input >> 5) & 1);
    if (right_pressed && left_pressed) { current_input |= (1 << 4); current_input |= (1 << 5); }

    input_state = current_input;
  }

  if (rom_data != NULL) {
    gb.direct.joypad = input_state;
    // 描画と音声処理を実行 (音声は audio_callback 経由で出力される)
    gb_run_frame(&gb);
  }
}