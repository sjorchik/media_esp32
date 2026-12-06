#pragma once
#include <stdint.h>

#include "proto/proto_table.h"

enum class Origin : uint8_t { Link, Console };

// Команда після валідації роутером. arg: SrcId (SRC), 0/1 (SHUF, SCOPE, AUTOSTART), 0..2 (REP),
// бітова маска sd|usb<<1 (DbgMedia).
// M11c1: другий аргумент arg2 (біти uint16_t, значення до 65535 без втрати; читати через u1()/u2()):
//   LIST/FLIST = (перший, кількість), PLAYFILE = (n, id); hasArg2 = arg2 містить значення
//   (LIST/FLIST завжди; PLAYFILE — якщо id задано: id = 0 це не «id немає»).
// Розкладка: поля впорядковано без байтів вирівнювання: 2+2+1+1+1 = 7 → sizeof = 8.
// До M11c1 було 6 ({id, arg, origin}: 1+1 вирівнювання+2+1+1 вирівнювання). Конструктор лишає чинну форму Cmd{id, arg, origin}.
struct Cmd {
  int16_t arg;
  int16_t arg2;
  proto::CmdId id;
  Origin origin;
  uint8_t hasArg2;

  Cmd() = default;  // як і раніше: без ініціалізації; Cmd{} дає нулі
  constexpr Cmd(proto::CmdId i, int16_t a = 0, Origin o = Origin::Link, int16_t a2 = 0, bool has2 = false)
      : arg(a), arg2(a2), id(i), origin(o), hasArg2(has2 ? 1 : 0) {}

  void setArgs(uint16_t a, uint16_t b, bool has2) {
    arg = (int16_t)a;
    arg2 = (int16_t)b;
    hasArg2 = has2 ? 1 : 0;
  }
  uint16_t u1() const { return (uint16_t)arg; }
  uint16_t u2() const { return (uint16_t)arg2; }
};
static_assert(sizeof(Cmd) == 8, "Cmd: 2+2+1+1+1 -> 8 Б (+2 Б на елемент черги порівняно з M11b)");
