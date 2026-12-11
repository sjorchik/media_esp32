#pragma once
#include <stdint.h>

#include "config.h"
#include "media/imedia.h"
#include "media/playlist.h"
#include "sources/folder_tree.h"

struct ScanStats {
  uint32_t wallMs = 0, busyMs = 0;   // загальний час / час, витрачений у step()
  uint32_t entries = 0;              // прочитано записів каталогів
  uint16_t tracks = 0, foldersTotal = 0, foldersWithTracks = 0;
  uint32_t hidden = 0;               // приховані та імена з "."
  uint32_t longName = 0;             // імʼя/шлях не вмістилися в буфер
  uint32_t deepDirs = 0;             // каталоги глибше kScanMaxDepth
  uint32_t dirErr = 0;               // каталоги, які не відкрилися
  uint32_t dropped = 0;              // mp3, що не влізли в арену (скан зупиняється на першому)
#if ENABLE_USB_CH376
  uint32_t advMaxMs = 0;             // M4c1: найдовший один крок (один виклик nextEntry/openDir), мс — верхня межа затримки реакції на команду
#endif
  bool overflow = false;
};

// Обхід дерева порціями: step() робить роботу не довше budgetMs і повертає керування.
// Порядок: файли каталогу (у порядку записів FAT) → підкаталоги (у порядку записів), глибина ≤ kScanMaxDepth.
// Рівень 0 = корінь. Лише *.mp3 (регістр байдужий); імена на "." і hidden ігноруються.
// M12a: таблицю папок (стек предків, відкладена реєстрація, глибина) веде FolderTree; Scanner лише повідомляє enter/leave/addTrack.
class Scanner {
 public:
  enum class St : uint8_t { Idle, Running, Done, Overflow, Failed };

  void start(IMedia& m, Playlist& pl);
  St step(uint32_t budgetMs);
  void abort();                      // закрити всі каталоги, стан Idle
  St state() const { return st_; }
  const ScanStats& stats() const { return stats_; }

 private:
  struct Level {      // M12b: 3 Б (було 8): дескриптор каталогу ≤ 127, шлях < 256
    int8_t h;           // -1 = закрито
    uint8_t pathLen;    // довжина path_ для цього каталогу (< kScanPathMax ≤ 256)
    uint8_t pass;       // 0 = файли, 1 = підкаталоги
  };
  static_assert(kScanPathMax <= 256, "Level::pathLen — uint8_t");
  static_assert(kScanMaxDepth + 1 <= 127, "Level::h — int8_t");
  using Tree = FolderTree<Playlist, (kScanMaxDepth + 1 < 16 ? (unsigned)(kScanMaxDepth + 1) : 16u)>;
  Level mkLevel(int h, uint16_t pathLen) const;
  void advance();
  void popLevel();
  void closeAll();
  void finish();
  bool descend(const char* name, size_t n);  // зайти в підкаталог name (перевірки глибини/довжини шляху, openDir)
  const char* dirPath() const { return pathLen_ ? path_ : "/"; }

  IMedia* m_ = nullptr;
  Playlist* pl_ = nullptr;
  St st_ = St::Idle;
  ScanStats stats_;
  uint32_t t0_ = 0;
  int depth_ = 0;
  uint16_t pathLen_ = 0;
  Level lv_[kScanMaxDepth + 1];
  Tree tree_;                        // M12a: стек предків і реєстрація папок
  char path_[kScanPathMax] = {0};
  MediaEntry e_;
};



