#pragma once

#include <helpers/ui/LGFXDisplay.h>
#include <helpers/ui/observer-tft480/SpriteCanvas.h>

class TFT480Device : public LGFX_Device {
  lgfx::Bus_SPI bus;
#ifdef TFT480_ST7796
  lgfx::Panel_ST7796 panel;
#else
  lgfx::Panel_ILI9488 panel;  // LovyanGFX converts sprite pixels to RGB666 on SPI
#endif
  lgfx::Touch_XPT2046 touch;
  lgfx::Light_PWM light;

public:
  TFT480Device() {
    // RadioLib uses the default SPIClass (HSPI = SPI3 on Arduino ESP32-S3).
    auto b = bus.config();
    b.spi_host = SPI2_HOST;
    b.dma_channel = SPI_DMA_CH_AUTO;
    b.spi_3wire = false;
    b.freq_write = TFT480_SPI_FREQ;
    b.pin_sclk = PIN_TFT480_SCLK;
    b.pin_mosi = PIN_TFT480_MOSI;
    b.pin_miso = PIN_TFT480_MISO;
    b.pin_dc = PIN_TFT480_DC;
    bus.config(b);
    panel.setBus(&bus);

    auto p = panel.config();
    p.pin_cs = PIN_TFT480_CS;
    p.pin_rst = PIN_TFT480_RST;
    p.readable = false;
    p.bus_shared = true;
    p.invert = TFT480_INVERT;
    panel.config(p);

    auto t = touch.config();
    t.spi_host = b.spi_host;
    t.pin_sclk = b.pin_sclk;
    t.pin_mosi = b.pin_mosi;
    t.pin_miso = b.pin_miso;
    t.pin_cs = PIN_TOUCH480_CS;
    t.pin_int = PIN_TOUCH480_IRQ;
    t.bus_shared = true;
    t.freq = 2000000;
    t.x_min = TOUCH480_X_MIN;
    t.x_max = TOUCH480_X_MAX;
    t.y_min = TOUCH480_Y_MIN;
    t.y_max = TOUCH480_Y_MAX;
    t.offset_rotation = TOUCH480_ROTATION;
    touch.config(t);
    panel.setTouch(&touch);

    auto l = light.config();
    l.pin_bl = PIN_TFT480_BL;
    l.freq = 5000;
    l.pwm_channel = 7;
    light.config(l);
    panel.setLight(&light);
    setPanel(&panel);
  }
};

class TFT480Display : public LGFXDisplay {
public:
  tft480::SpriteCanvas canvas;
  bool dashboard = false;
  bool running = false;
  int pendingRotation = -1;
  bool messageStarted = false;
  ColorVal messageBg = 0;
  void beginMessage() {
    if (messageStarted) return;
    messageStarted = true;
    LGFXDisplay::startFrame(tft480::bezel);
    buffer.fillRoundRect(1, 1, width()-2, height()-2, 2, tft480::edge);
    buffer.fillRoundRect(2, 2, width()-4, height()-4, 1, messageBg);
  }

  explicit TFT480Display(TFT480Device& device) : LGFXDisplay(480, 320, device) {}

  bool begin() {
    static_assert(TFT480_ROTATION & 1, "Use a landscape rotation: 1, 3, 5 or 7");
    pinMode(PIN_TOUCH480_CS, OUTPUT);
    digitalWrite(PIN_TOUCH480_CS, HIGH);
    if (!display->init()) {
      Serial.println("TFT480: panel initialization failed");
      return false;
    }
    display->setColorDepth(16);
    setFlipped(false);
    buffer.setPsram(true);
    buffer.setColorDepth(16);
    if (!canvas.begin() || !buffer.createSprite(width(), height())) {
      Serial.println("TFT480: sprite allocation failed");
      return false;
    }
    Serial.printf("TFT480: free heap %u, PSRAM %u after sprites\n", ESP.getFreeHeap(), ESP.getFreePsram());
    UIColor::window_bkg = tft480::black;
    UIColor::primary_txt = tft480::white;
    UIColor::corp_blue = tft480::blue;
    UIColor::warning_txt = tft480::amber;
    turnOn();
    return true;
  }

  // The shared observer renders boot, setup and power messages at 3x.
  // Home uses native pixels. Clear the smaller sprite only for messages.
  void startFrame(ColorVal bg = UIColor::window_bkg) override {
    dashboard = false;
    messageBg = bg;
    messageStarted = false;
    if (!running) beginMessage();
  }
  void setColor(ColorVal color) override {
    beginMessage();
    LGFXDisplay::setColor(color);
  }
  // Center the shared 64-row layouts in the 106-row boot sprite.
  void setCursor(int x, int y) override {
    beginMessage();
    LGFXDisplay::setCursor(x == 0 ? 4 : x, y + 20);
  }
  void drawXbm(int x, int y, const uint8_t* bits, int w, int h) override {
    LGFXDisplay::drawXbm(x, y + 20, bits, w, h);
  }
  void endFrame() override {
    if (!dashboard) {
      if (running) canvas.showMessage(buffer);
      else LGFXDisplay::endFrame();  // before the mesh loop starts
    }
  }
  bool releaseBus() {
    if (!canvas.finish(*display)) return false;
    if (pendingRotation >= 0) {
      display->setRotation(pendingRotation);
      pendingRotation = -1;
    }
    return true;
  }
  void service(uint32_t started) {
    if (_isOn && pendingRotation < 0) canvas.service(*display, started);
  }
  void dim(bool low) {
    uint8_t value = low ? 40 : 200;
    if (display->getBrightness() != value) display->setBrightness(value);
  }
  bool sample(int& x, int& y) {
    lgfx::touch_point_t pt;
    if (!display->getTouchRaw(&pt)) return false;
#ifdef TOUCH480_DEBUG
    Serial.printf("Touch raw %d %d", pt.x, pt.y);
#endif
    display->convertRawXY(&pt);
    x = pt.x;
    y = pt.y;
#ifdef TOUCH480_DEBUG
    Serial.printf(" -> %d %d\n", x, y);
#endif
    return true;
  }

  void setFlipped(bool flipped) override {
    canvas.invalidate();
    pendingRotation = TFT480_ROTATION ^ (flipped ? 2 : 0);
    releaseBus();
  }
  void turnOn() override {
    _isOn = true;
    display->setBrightness(200);
  }
  void turnOff() override {
    canvas.invalidate();
    _isOn = false;
    display->setBrightness(0);
  }
};
