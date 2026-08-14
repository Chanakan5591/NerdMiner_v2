#include "displayDriver.h"

#ifdef M5FIRE_DISPLAY

#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include <M5Unified.h>
#include <WiFi.h>

#include "OpenFontRender.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "media/images_320_170.h"
#include "media/myFonts.h"
#include "monitor.h"
#include "drivers/storage/storage.h"
#include "version.h"
#include "wManager.h"

extern monitor_data mMonitor;
extern TSettings Settings;

namespace {
constexpr int WIDTH = 320;
constexpr int HEIGHT = 240;
constexpr int CONTENT_HEIGHT = 170;
constexpr int STATUS_HEIGHT = HEIGHT - CONTENT_HEIGHT;
constexpr int RGB_PIN = 15;
constexpr int RGB_COUNT = 10;
constexpr uint8_t RGB_MAX_BRIGHTNESS = 16;

M5Canvas canvas(&M5.Display);
OpenFontRender render;
Adafruit_NeoPixel fireLeds(RGB_COUNT, RGB_PIN, NEO_GRB + NEO_KHZ800);
SemaphoreHandle_t displayMutex = nullptr;

bool canvasReady = false;
bool displayOn = true;
bool forceRedraw = true;
uint8_t rotation = 1;
int appliedBrightness = -1;
int appliedInvert = -1;
NMState previousLedState = NM_waitingConfig;
uint8_t ledBrightness = RGB_MAX_BRIGHTNESS;
int8_t ledDirection = -1;
TaskHandle_t ledTaskHandle = nullptr;

class DisplayLock
{
public:
  DisplayLock() : locked_(displayMutex && xSemaphoreTake(displayMutex, pdMS_TO_TICKS(250)) == pdTRUE) {}
  ~DisplayLock() { if (locked_) xSemaphoreGive(displayMutex); }
  explicit operator bool() const { return locked_; }
private:
  bool locked_;
};

void applyDisplaySettings()
{
  const int brightness = constrain(Settings.Brightness, 0, 255);
  if (brightness != appliedBrightness)
  {
    M5.Display.setBrightness(brightness);
    appliedBrightness = brightness;
  }

  const int invert = Settings.invertColors ? 1 : 0;
  if (invert != appliedInvert)
  {
    M5.Display.invertDisplay(invert != 0);
    appliedInvert = invert;
    forceRedraw = true;
  }
}

void printLine(M5Canvas &target, const String &text, int x, int y,
               uint16_t color = TFT_WHITE, const lgfx::IFont *font = &fonts::Font2,
               lgfx::textdatum_t datum = lgfx::textdatum_t::top_left)
{
  target.setFont(font);
  target.setTextSize(1);
  target.setTextDatum(datum);
  target.setTextColor(color);
  target.drawString(text, x, y);
}

void drawBattery(M5Canvas &target)
{
  int level = M5.Power.getBatteryLevel();
  level = constrain(level, 0, 100);
  const bool charging = M5.Power.isCharging() == m5::Power_Class::is_charging;

  const int x = 251;
  const int y = 180;
  const int w = 48;
  const int h = 19;
  target.drawRoundRect(x, y, w, h, 3, TFT_WHITE);
  target.fillRect(x + w, y + 5, 4, h - 10, TFT_WHITE);
  const int fill = map(level, 0, 100, 0, w - 6);
  const uint16_t color = level <= 25 ? TFT_RED : (charging ? TFT_CYAN : TFT_GREEN);
  if (fill > 0) target.fillRect(x + 3, y + 3, fill, h - 6, color);

  String label = String(level) + "%";
  if (charging) label += "+";
  printLine(target, label, x + w / 2, y + 24, TFT_WHITE, &fonts::Font2,
            lgfx::textdatum_t::top_center);
}

void drawStatusBar(M5Canvas &target)
{
  target.fillRect(0, CONTENT_HEIGHT, WIDTH, STATUS_HEIGHT, 0x1082);
  target.drawFastHLine(0, CONTENT_HEIGHT, WIDTH, 0xDEDB);

  const bool connected = WiFi.status() == WL_CONNECTED;
  const uint16_t wifiColor = connected ? TFT_GREEN : TFT_YELLOW;
  const String network = connected ? "WiFi " + WiFi.localIP().toString() : "WiFi: setup/connecting";
  printLine(target, network, 8, 178, wifiColor);

  String pool = "Pool " + Settings.PoolAddress + ":" + String(Settings.PoolPort);
  if (pool.length() > 35) pool = pool.substring(0, 34) + "~";
  printLine(target, pool, 8, 199, TFT_WHITE);
  printLine(target, "A PREV     B LCD / ROTATE     C NEXT", 8, 221, 0xBDF7);
  drawBattery(target);
}

void pushCanvas()
{
  if (displayOn && canvasReady)
  {
    canvas.pushSprite(0, 0);
    forceRedraw = false;
  }
}

void drawCanvasFailure(const char *title)
{
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.setTextColor(TFT_RED);
  M5.Display.setCursor(12, 20);
  M5.Display.println(title);
  M5.Display.setTextColor(TFT_WHITE);
  M5.Display.println("PSRAM canvas unavailable.");
  M5.Display.println("Mining continues; check serial log.");
}

void renderMiner(unsigned long mElapsed)
{
  mining_data data = getMiningData(mElapsed);
  canvas.pushImage(0, 0, MinerWidth, MinerHeight, MinerScreen);

  render.setFontSize(35);
  render.rdrawString(data.currentHashRate.c_str(), 118, 114, TFT_BLACK);
  render.setFontSize(18);
  render.rdrawString(data.totalMHashes.c_str(), 268, 138, TFT_BLACK);
  render.drawString(data.templates.c_str(), 186, 20, 0xDEDB);
  render.drawString(data.bestDiff.c_str(), 186, 48, 0xDEDB);
  render.drawString(data.completedShares.c_str(), 186, 76, 0xDEDB);
  render.setFontSize(14);
  render.rdrawString(data.timeMining.c_str(), 315, 104, 0xDEDB);
  render.setFontSize(24);
  render.drawString(data.valids.c_str(), 285, 56, 0xDEDB);
  render.setFontSize(10);
  render.rdrawString(data.temp.c_str(), 239, 1, TFT_BLACK);
  render.rdrawString(data.currentTime.c_str(), 286, 1, TFT_BLACK);

  Serial.printf(">>> Completed %s share(s), %s Khashes, avg. hashrate %s KH/s\n",
                data.completedShares.c_str(), data.totalKHashes.c_str(), data.currentHashRate.c_str());
}

void renderClock(unsigned long mElapsed)
{
  clock_data data = getClockData(mElapsed);
  canvas.pushImage(0, 0, minerClockWidth, minerClockHeight, minerClockScreen);

  render.setFontSize(25);
  render.rdrawString(data.currentHashRate.c_str(), 94, 129, TFT_BLACK);
  printLine(canvas, data.btcPrice, 202, 3, TFT_BLACK, &fonts::FreeSansBold9pt7b);
  render.setFontSize(18);
  render.rdrawString(data.blockHeight.c_str(), 254, 140, TFT_BLACK);
  printLine(canvas, data.currentTime, 130, 50, 0xDEDB, &fonts::FreeSansBold24pt7b);
}

void renderGlobal(unsigned long mElapsed)
{
  coin_data data = getCoinData(mElapsed);
  canvas.pushImage(0, 0, globalHashWidth, globalHashHeight, globalHashScreen);

  printLine(canvas, data.btcPrice, 198, 3, TFT_BLACK, &fonts::FreeSansBold9pt7b);
  printLine(canvas, data.currentTime, 268, 3, TFT_BLACK, &fonts::FreeSansBold9pt7b);
  printLine(canvas, data.halfHourFee, 302, 52, 0x9C92, &fonts::FreeSans9pt7b,
            lgfx::textdatum_t::top_right);
  printLine(canvas, data.netwrokDifficulty, 302, 88, 0x9C92, &fonts::FreeSans9pt7b,
            lgfx::textdatum_t::top_right);
  render.setFontSize(17);
  render.rdrawString(data.globalHashRate.c_str(), 274, 145, TFT_BLACK);
  render.setFontSize(28);
  render.rdrawString(data.blockHeight.c_str(), 140, 104, 0xDEDB);

  const int progressWidth = constrain(static_cast<int>(138 * data.progressPercent / 100.0f), 0, 138);
  canvas.fillRect(2, 149, progressWidth, 19, 0xDEDB);
  printLine(canvas, data.remainingBlocks, 72, 159, TFT_BLACK, &fonts::Font2,
            lgfx::textdatum_t::middle_center);
}

void renderPrice(unsigned long mElapsed)
{
  clock_data data = getClockData(mElapsed);
  canvas.pushImage(0, 0, priceScreenWidth, priceScreenHeight, priceScreen);

  render.setFontSize(25);
  render.rdrawString(data.currentHashRate.c_str(), 94, 129, TFT_BLACK);
  render.setFontSize(18);
  render.rdrawString(data.blockHeight.c_str(), 254, 138, TFT_WHITE);
  printLine(canvas, data.currentTime, 222, 3, TFT_BLACK, &fonts::FreeSansBold9pt7b);
  printLine(canvas, data.btcPrice, 300, 58, 0xDEDB, &fonts::FreeSansBold24pt7b,
            lgfx::textdatum_t::top_right);
}

void renderScreen(unsigned long mElapsed, void (*renderer)(unsigned long))
{
  DisplayLock lock;
  if (!lock || !displayOn) return;

  applyDisplaySettings();
  if (!canvasReady)
  {
    if (forceRedraw)
    {
      drawCanvasFailure("M5Stack FIRE display warning");
      forceRedraw = false;
    }
    return;
  }

  renderer(mElapsed);
  drawStatusBar(canvas);
  pushCanvas();
}

void updateFireLeds()
{
  if (mMonitor.NerdStatus != previousLedState)
  {
    previousLedState = mMonitor.NerdStatus;
    ledBrightness = mMonitor.NerdStatus == NM_waitingConfig ? RGB_MAX_BRIGHTNESS : 2;
    ledDirection = 1;
  }

  uint8_t red = 0;
  uint8_t green = 0;
  uint8_t blue = 0;
  uint8_t fadeStep = 0;

  switch (mMonitor.NerdStatus)
  {
    case NM_waitingConfig:
      red = 255;
      green = 180;
      break;
    case NM_Connecting:
      blue = 255;
      fadeStep = 1;
      break;
    case NM_hashing:
      green = 255;
      fadeStep = 2;
      break;
  }

  fireLeds.setBrightness(ledBrightness);
  for (int i = 0; i < RGB_COUNT; ++i)
  {
    fireLeds.setPixelColor(i, fireLeds.Color(red, green, blue));
  }
  fireLeds.show();

  if (fadeStep)
  {
    int next = ledBrightness + ledDirection * fadeStep;
    if (next <= 2 || next >= RGB_MAX_BRIGHTNESS)
    {
      ledDirection = -ledDirection;
      next = constrain(next, 2, static_cast<int>(RGB_MAX_BRIGHTNESS));
    }
    ledBrightness = static_cast<uint8_t>(next);
  }
}

void fireLedTask(void *)
{
  while (true)
  {
    updateFireLeds();
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}
} // namespace

void m5fireDisplay_Init(void)
{
  Serial.println("M5Stack FIRE display driver initialized");

  auto config = M5.config();
  config.serial_baudrate = 0;
  config.clear_display = true;
  config.output_power = false;
  config.internal_imu = false;
  config.internal_rtc = false;
  config.internal_spk = false;
  config.internal_mic = false;
  config.external_imu = false;
  config.external_rtc = false;
  M5.begin(config);

  displayMutex = xSemaphoreCreateMutex();
  rotation = 1;
  M5.Display.setRotation(rotation);
  M5.Display.setBrightness(constrain(Settings.Brightness, 0, 255));
  M5.Display.invertDisplay(Settings.invertColors);
  appliedBrightness = constrain(Settings.Brightness, 0, 255);
  appliedInvert = Settings.invertColors ? 1 : 0;

  canvas.setColorDepth(16);
  canvas.setPsram(true);
  canvasReady = canvas.createSprite(WIDTH, HEIGHT) != nullptr;
  if (canvasReady)
  {
    canvas.setSwapBytes(true);
    canvas.fillScreen(TFT_BLACK);
    render.setDrawer(canvas);
    render.setLineSpaceRatio(0.9);
    if (render.loadFont(DigitalNumbers, sizeof(DigitalNumbers)))
    {
      Serial.println("M5Stack FIRE: OpenFontRender initialization failed");
    }
  }
  else
  {
    Serial.println("M5Stack FIRE: unable to allocate 320x240 PSRAM canvas");
    drawCanvasFailure("M5Stack FIRE display warning");
  }

  fireLeds.begin();
  fireLeds.setBrightness(RGB_MAX_BRIGHTNESS);
  fireLeds.clear();
  fireLeds.show();
  const BaseType_t ledTaskCreated = xTaskCreatePinnedToCore(
      fireLedTask, "FireRGB", 2048, nullptr, 1, &ledTaskHandle, 1);
  if (ledTaskCreated != pdPASS)
  {
    Serial.println("M5Stack FIRE: RGB status task could not start");
    updateFireLeds();
  }

  Serial.printf("M5Stack FIRE: board=%d, PSRAM=%u bytes, canvas=%s, LEDs=%d\n",
                static_cast<int>(M5.getBoard()), ESP.getPsramSize(),
                canvasReady ? "ready" : "fallback", RGB_COUNT);
}

void m5fireDisplay_AlternateScreenState(void)
{
  DisplayLock lock;
  if (!lock) return;

  displayOn = !displayOn;
  if (displayOn)
  {
    M5.Display.wakeup();
    M5.Display.setBrightness(constrain(Settings.Brightness, 0, 255));
    forceRedraw = true;
  }
  else
  {
    M5.Display.sleep();
  }
  Serial.printf("M5Stack FIRE: display %s\n", displayOn ? "on" : "off");
}

void m5fireDisplay_AlternateRotation(void)
{
  DisplayLock lock;
  if (!lock) return;

  rotation = rotation == 1 ? 3 : 1;
  M5.Display.setRotation(rotation);
  forceRedraw = true;
  Serial.printf("M5Stack FIRE: rotation %u\n", rotation);
}

void m5fireDisplay_MinerScreen(unsigned long mElapsed) { renderScreen(mElapsed, renderMiner); }
void m5fireDisplay_ClockScreen(unsigned long mElapsed) { renderScreen(mElapsed, renderClock); }
void m5fireDisplay_GlobalHashScreen(unsigned long mElapsed) { renderScreen(mElapsed, renderGlobal); }
void m5fireDisplay_BTCprice(unsigned long mElapsed) { renderScreen(mElapsed, renderPrice); }

void m5fireDisplay_LoadingScreen(void)
{
  DisplayLock lock;
  if (!lock) return;

  if (!canvasReady)
  {
    drawCanvasFailure("NerdMiner starting");
    return;
  }

  canvas.pushImage(0, 0, initWidth, initHeight, initScreen);
  canvas.fillRect(0, CONTENT_HEIGHT, WIDTH, STATUS_HEIGHT, 0x1082);
  printLine(canvas, String("NerdMiner ") + CURRENT_VERSION, 16, 183, TFT_WHITE,
            &fonts::FreeSansBold12pt7b);
  printLine(canvas, "M5Stack FIRE v2.6 / v2.7", 16, 212, 0xBDF7);
  pushCanvas();
}

void m5fireDisplay_SetupScreen(void)
{
  DisplayLock lock;
  if (!lock) return;

  if (!canvasReady)
  {
    drawCanvasFailure("NerdMiner setup mode");
    return;
  }

  canvas.pushImage(0, 0, setupModeWidth, setupModeHeight, setupModeScreen);
  canvas.fillRect(0, CONTENT_HEIGHT, WIDTH, STATUS_HEIGHT, 0x1082);
  printLine(canvas, String("AP: ") + DEFAULT_SSID + "  PASS: " + DEFAULT_WIFIPW,
            8, 178, TFT_YELLOW);
  printLine(canvas, String("Open http://") + WiFi.softAPIP().toString(), 8, 199, TFT_WHITE);
  printLine(canvas, "Hold C at boot to edit saved settings", 8, 221, 0xBDF7);
  pushCanvas();
}

void m5fireDisplay_AnimateCurrentScreen(unsigned long frame)
{
  (void)frame;
}

void m5fireDisplay_DoLedStuff(unsigned long frame)
{
  (void)frame;
  // The board task keeps RGB status alive while WiFiManager is blocking.
  if (ledTaskHandle == nullptr) updateFireLeds();
}

CyclicScreenFunction m5fireDisplayCyclicScreens[] = {
    m5fireDisplay_MinerScreen,
    m5fireDisplay_ClockScreen,
    m5fireDisplay_GlobalHashScreen,
    m5fireDisplay_BTCprice,
};

DisplayDriver m5fireDisplayDriver = {
    m5fireDisplay_Init,
    m5fireDisplay_AlternateScreenState,
    m5fireDisplay_AlternateRotation,
    m5fireDisplay_LoadingScreen,
    m5fireDisplay_SetupScreen,
    m5fireDisplayCyclicScreens,
    m5fireDisplay_AnimateCurrentScreen,
    m5fireDisplay_DoLedStuff,
    SCREENS_ARRAY_SIZE(m5fireDisplayCyclicScreens),
    0,
    WIDTH,
    HEIGHT,
};

#endif // M5FIRE_DISPLAY
