#pragma once
#include <stddef.h>
#include <stdint.h>

#include "config.h"

// M9b/C. Маркер «де зараз задача app» (loopTask). Лише діагностичні збірки (DBG_CMDS): у релізі APP_WHERE() — порожня вставка, нуль байтів.
//
// Навколо виклику, що ПОТЕНЦІЙНО блокує (мʼютекс, черга, виклик BT-стека, SdFat/USB, запис NVS), ставиться
//     APP_WHERE("nvs:mutex");           // мітка діє до кінця блоку {}
// Мітки вкладені (стек до kDepth): сторожа бачить найглибшу мітку й зовнішні. Виклики з ІНШИХ задач ігноруються (Scope перевіряє, що
// поточна задача — та, яку зареєструвала bindCurrentTask() у setup()), тож той самий код (Log, NvsStore) можна позначати без розбору, хто його кличе.
// Мітка — рядковий літерал (зберігається покажчик). Читання з іншої задачі (сторожа sdsrc, esp_timer) — без блокувань, значення «приблизні».
namespace AppWhere {

#if DBG_CMDS

inline constexpr uint8_t kDepth = 4;

void bindCurrentTask();   // setup(): запамʼятати задачу app (native: no-op, «поточна» задача завжди app)
void reset();             // лише тести

class Scope {
 public:
  explicit Scope(const char* label);
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  const char* label_;
  uint32_t t0_;
  bool on_;
};

struct Snap {
  uint8_t depth;                 // скільки міток активні (0 — app «вільна»: між мітками)
  const char* where[kDepth];     // [0] — найглибша (де застрягла), далі зовнішні
  uint32_t sinceMs[kDepth];      // скільки мс кожна мітка вже діє (на момент now)
  const char* worstWhere;        // найдовша ЗАВЕРШЕНА мітка від старту/скидання
  uint32_t worstMs;
};

Snap snapshot(uint32_t nowMs);
// «app у <де> N мс (< зовнішня M мс)»; без активних міток — «app: активних міток нема». Повертає довжину.
size_t format(const Snap& s, char* out, size_t cap);

#else

inline void bindCurrentTask() {}
inline void reset() {}

#endif

}  // namespace AppWhere

#if DBG_CMDS
#define APPW_CAT2_(a, b) a##b
#define APPW_CAT_(a, b) APPW_CAT2_(a, b)
#define APP_WHERE(label) AppWhere::Scope APPW_CAT_(appw_, __LINE__)(label)
#else
#define APP_WHERE(label) ((void)0)
#endif
