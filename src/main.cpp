#include <Arduino.h>
#include "esp_bt.h"

#include "audio/audio_out.h"
#include "audio/audio_task.h"
#include "config.h"
#include "console/console.h"
#include "core/app.h"
#include "core/commands.h"
#include "core/device_state.h"
#include "core/events.h"
#include "core/router.h"
#include "media/sd_media.h"
#if ENABLE_USB_CH376
#include "media/usb_media.h"
#include "usb/usb_presence.h"
#endif
#include "proto/link.h"
#include "sources/sd_source.h"
#include "sources/stub_source.h"
#include "storage/boot_guard_store.h"
#include "storage/nvs_store.h"
#if DBG_CMDS
#include "storage/storage_dbg.h"
#endif
#include "util/app_where.h"
#include "util/diag.h"
#include "util/heap_phases.h"
#include "util/log.h"

// btInUse() визначає саме ядро Arduino (esp32-hal-bt.c, повертає true для збірки з BT),
// тому свого визначення тут немає: initArduino() не звільняє памʼять BT Classic.
// BLE-частину звільняємо самі нижче.

AudioOut g_audio;
SourceManager g_sources;
BtSource g_bt;

Mp3Player g_dec;  // M4b4: один декодер на всі файлові джерела (задача mp3 одна)
static SdMedia s_sdMedia;
SdSource g_sd(s_sdMedia, g_dec);  // SD: hot-plug, скан, плейлист (M3a)
#if ENABLE_USB_CH376
static UsbMedia s_usbMedia;
UsbSource g_usb(s_usbMedia, g_dec);  // M4b4: USB-флешка як повноцінне джерело
#define USB_SRC g_usb
#else
static StubSource s_usb(SrcId::USB);
#define USB_SRC s_usb
#endif
static QueueHandle_t s_cmdQ = nullptr;
#if ENABLE_USB_CH376
static bool btCalm() { return !g_bt.linkBusy(); }  // M9b/B: BT-лінк не піднімається і не піднятий
#endif

void setup() {
  AudioOut::earlyMute();  // 1-й рядок: DAC у мʼюті (рівень залежить від DAC_MUTE_ACTIVE_HIGH)
  Log::begin();
#if RELEASE_BUILD
  // M8: у релізі LOGI вимкнено (LOG_LEVEL=2), тож банер друкується напряму. Префікс «медіамодуль WROOM fw=…» збережено; суфікс -release
  // і назва збірки — лише тут (READY,<fw>,<proto> на UART1 не змінюється).
  Log::logf('I', "main", "медіамодуль WROOM fw=%s-release proto=%d build=%s", FW_VERSION, kProtoVer, BUILD_NAME);
#else
  LOGI("main", "медіамодуль WROOM fw=%s proto=%d", FW_VERSION, kProtoVer);
#endif

#if RELEASE_BLE_MEM
  esp_err_t er = esp_bt_controller_mem_release(ESP_BT_MODE_BLE);  // лише BT Classic
  LOGI("main", "bt mem_release(BLE): %d", (int)er);
#endif

  Diag::registerTask("app", xTaskGetCurrentTaskHandle());
  AppWhere::bindCurrentTask();  // M9b/C: APP_WHERE() відстежує лише цю задачу
  NvsStore::begin();
#if ENABLE_USB_CH376
  UsbVolume::installNvsGate();  // M4c3: записи NVS при активному USB йдуть під замком USB-тому
  UsbVolume::setCalmHook(btCalm);  // M9b/B: кеш секторів скану росте лише при спокійному BT-лінку
#endif
  BootGuard::init();  // захист від петлі аварій: до будь-якого відновлення резюме
  DeviceState::init();
  g_audio.begin();

  s_cmdQ = xQueueCreate(kCmdQueueDepth, sizeof(Cmd));
  Router::init(s_cmdQ);
  g_sources.begin(&g_audio, &g_bt, &g_sd, &USB_SRC);

  Link::begin();
  Console::begin();
  AudioTask::begin(g_audio);

  Events::ready();  // READY,<fw>,1; початковий стан src=off, state=idle, DAC замʼючений
#if ENABLE_USB_CH376
  UsbPresence::begin(millis());  // M4c2: фонова ініціалізація чіпа CH376S через kUsbPresInitDelayMs — READY/HB і інші джерела не чекають
#endif
  Diag::logHeap("boot-no-bt");
#if ENABLE_USB_CH376 && DBG_CMDS
  HeapPhase::printCaps("boot-no-bt", "");
#endif
  g_bt.startStack();  // BT-стек піднімається один раз; після цього лишається ініціалізованим
  Diag::logHeap("boot");
#if ENABLE_USB_CH376 && DBG_CMDS
  HeapPhase::printCaps("bt-started", "");
#endif
  Diag::logTasks();
  g_sources.resumeLast();  // M7b: сама перевіряє AUTOSTART з NVS і режим захисту
}

void loop() {
  Cmd c;
#if ENABLE_USB_CH376
  // M4c1: під час скану USB не чекаємо чергу 10 мс між порціями скану (черга все одно обслуговується щоітерації)
  const TickType_t waitTicks = g_sources.wantsFastLoop() ? (TickType_t)kScanFastWaitTicks : pdMS_TO_TICKS(10);
#else
  const TickType_t waitTicks = pdMS_TO_TICKS(10);
#endif
  bool got;
  {
    APP_WHERE("loop:queue");  // очікування черги команд (норма: до 10 мс)
    got = xQueueReceive(s_cmdQ, &c, waitTicks) == pdTRUE;
  }
  if (got) {
    APP_WHERE("loop:handle");
    do {
      g_sources.handle(c);
    } while (xQueueReceive(s_cmdQ, &c, 0) == pdTRUE);
  }
  uint32_t now = millis();
  {
    APP_WHERE("loop:sources");
    g_sources.loop(now);
  }
  BootGuard::tick(now);      // через kBootStableMs лічильник аварій → 0
#if DBG_CMDS
  {
    APP_WHERE("loop:storage_dbg");
    StorageDbg::service();   // DBG boot/settings виконує loopTask
  }
#endif
  {
    APP_WHERE("loop:diag");
    Diag::tick(now);
  }
#if ENABLE_USB_CH376 && DBG_CMDS
  {  // M4c3: сторож глобального min_free (знаходить фазу)
    char ctx[40];
    snprintf(ctx, sizeof ctx, "src=%s pres=%s", srcName(g_sources.current()), usbPresName(UsbPresence::state()));
    HeapPhase::watch(now, ctx);
  }
#endif
}

