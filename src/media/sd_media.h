#pragma once
#include "media/imedia.h"

// Реалізація IMedia/IFileReader для SD на SdFat. Увесь SdFat — лише в sd_media.cpp
// (стан у файлових статиках: один слот SD, один читач). Заголовок легкий.
class SdFileReader final : public IFileReader {
 public:
  bool open(const char* path) override;
  size_t read(void* dst, size_t n) override;
  bool seek(uint32_t pos) override;
  uint32_t size() const override { return size_; }
  uint32_t pos() const override { return pos_; }
  bool isOpen() const override;
  bool failed() const override { return failed_; }
  void close() override;

 private:
  uint32_t pos_ = 0, size_ = 0;
  bool failed_ = false;
};

class SdMedia final : public IMedia {
 public:
  bool begin() override;
  MediaEvent poll(uint32_t nowMs) override;
  bool mount() override;
  void unmount() override;
  bool mounted() const override;
  bool present() const override;
  void recheck() override;  // M8/5: без детектора — позачергова проба присутності (збій читання під час відтворення)
  int openDir(const char* path) override;
  int nextEntry(int h, MediaEntry& e) override;
  void closeDir(int h) override;
  IFileReader& reader() override { return reader_; }
  void info(MediaInfo& out) override;

  // M5c3: діагностика hot-plug (DBG,media). Читає файлові статики без блокувань, з будь-якої задачі.
  struct DbgSnap {
    bool present, mounted, cdStable, blocked, lostPending;
    int cdPin, cdLevel;      // cdPin/cdLevel: -1, якщо детектор вимкнено (kSdDetectOn); cdLevel — сирий рівень GPIO (0/1)
    uint32_t bounce, sim;    // зміни CD, відкинуті антидребезгом; події, видані poll() за імітацією
    uint8_t simPend;         // подія імітації, що чекає на poll() (0 = нема)
    // M8/5: спроби монтування без детектора (вимір часу невдалої спроби без картки; DBG,media)
    uint32_t probes, probeFail;                    // спроб усього / невдалих
    uint32_t failLastMs, failMaxMs, failAvgMs;     // тривалість невдалої спроби: остання / макс. / середня, мс
    uint32_t rmLastMs, rmMaxMs;                    // тривалість проби, що виявила виймання (мс)
    uint32_t heapMax;                              // найбільше падіння free heap за спробу, Б (лише DBG_CMDS)
  };
  static void dbgSnap(DbgSnap& o);
#if SKIP_TEST_CMDS
  // DBG,media,ins|rem: ставить подію, яку poll() видасть тим самим шляхом, що й справжню (rem — справжнє відмонтування,
  // далі звичайний авто-mount, якщо картка фізично є; ins при змонтованій картці — дубль). false = попередня ще не виконана.
  static bool dbgInject(MediaEvent ev);
#endif

 private:
  SdFileReader reader_;
};
