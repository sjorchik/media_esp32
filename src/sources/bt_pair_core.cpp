#include "sources/bt_pair_core.h"

void BtPairCore::reset() {
  open_ = false;
  attempt_ = false;
  fails_ = 0;
}

BtPairCore::Open BtPairCore::openWindow(uint32_t now) {
  const bool was = open_;
  open_ = true;
  until_ = now + cfg_.windowMs;  // повторне відкриття лише перезапускає таймер
  return was ? Open::Restarted : Open::Opened;
}

bool BtPairCore::tick(uint32_t now) {
  if (!open_ || !due(now, until_)) return false;
  open_ = false;
  return true;
}

bool BtPairCore::closeOnExit() {
  const bool was = open_;
  open_ = false;
  return was;
}

void BtPairCore::onConnected() {
  open_ = false;
  attempt_ = false;
  fails_ = 0;  // успішне підключення скидає лічильник
}

void BtPairCore::attemptStarted(uint32_t now) {
  attempt_ = true;
  attemptUntil_ = now + cfg_.attemptMs;
}

void BtPairCore::attemptEnded(uint32_t now) {
  if (!attempt_) return;
  attemptUntil_ = now + cfg_.graceMs;  // запізніла подія GAP усе ще належить цій спробі; лічильник не змінюємо
}

bool BtPairCore::onAuthFail(uint32_t now, bool peerMatch) {
  if (!peerMatch || !attemptActive(now)) return false;  // не реконект модуля до збереженого пристрою → ігноруємо
  if (fails_ < 255) fails_++;
  if (fails_ < cfg_.authFailMax) return false;
  fails_ = 0;
  attempt_ = false;
  return true;
}

void BtPairCore::onForgotten() {
  fails_ = 0;
  attempt_ = false;
}
