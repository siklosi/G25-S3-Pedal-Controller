#include "Pedal.h"

Pedal::Pedal(int pin, int id) : _pin(pin), _id(id) {}

void Pedal::begin() {
  pinMode(_pin, INPUT);
  // ESP32-S3 ADC is 12-bit by default (0-4095)
  // We can use analogReadResolution if needed, but default is usually 12
  analogReadResolution(12);
}

void Pedal::update() {
  // 1. Oversampling / Reading
  long sum = 0;
  int samples = 16;
  for (int i = 0; i < samples; i++) {
    sum += analogRead(_pin);
  }
  int rawAvg = sum / samples;
  // Revert to inverted reading as requested
  _currentRaw = 4095 - rawAvg;

  // Auto-Zero baseline drift tracking
  if (!_effectiveMinInit) {
    _effectiveMin = (float)_config.min;
    _effectiveMinInit = true;
    _lastZeroTrack = millis();
    _lastRawSample = _currentRaw;
  }

  bool isReversed = _config.min > _config.max;

  if (_config.autoZero) {
    const int maxDrift = 80; // safety ceiling: max +-80 ADC counts (~2% range)
    bool isStationary = abs(_currentRaw - _lastRawSample) <= 4;
    _lastRawSample = _currentRaw;

    if (isStationary && abs(_currentRaw - _config.min) <= maxDrift) {
      unsigned long now = millis();
      if (now - _lastZeroTrack >= 50) {
        _lastZeroTrack = now;
        float diff = (float)_currentRaw - _effectiveMin;
        int travelDir = isReversed ? -1 : 1;
        // Recover faster toward rest than drifting into pedal travel, without chasing noise spikes
        float trackAlpha = (diff * travelDir < 0.0f) ? 0.25f : 0.05f;
        _effectiveMin += diff * trackAlpha;
        _effectiveMin = constrain(_effectiveMin, (float)(_config.min - maxDrift),
                                  (float)(_config.min + maxDrift));
      }
    }
  } else {
    _effectiveMin = (float)_config.min;
  }

  int activeMin = (int)_effectiveMin;

  // 2. Normalize to Config Min/Max (0.0 - 1.0)
  // Determine actual effective range handling min > max (reverse pot)

  int start, end;

  int clampedRaw = _currentRaw;

  if (isReversed) {
    start = activeMin - _config.deadzoneStart;
    end = _config.max + _config.deadzoneEnd;
    // Clamp
    if (clampedRaw > start)
      clampedRaw = start;
    if (clampedRaw < end)
      clampedRaw = end;
  } else {
    start = activeMin + _config.deadzoneStart;
    end = _config.max - _config.deadzoneEnd;
    // Clamp
    if (clampedRaw < start)
      clampedRaw = start;
    if (clampedRaw > end)
      clampedRaw = end;
  }

  // Protect against zero or inverted range from extreme deadzones
  if (!isReversed && end <= start) {
    end = start + 1;
  } else if (isReversed && end >= start) {
    end = start - 1;
  }

  // 3. Map to 0-1000 (0.0% to 100.0%) for Curve lookup
  // map() handles start > end correctly
  long inputScaled = map(clampedRaw, start, end, 0, 1000);

  // Constrain just in case map extrapolates due to weird bounds (though we
  // clamped raw above)
  inputScaled = constrain(inputScaled, 0, 1000);

  if (_config.inverted) {
    inputScaled = 1000 - inputScaled;
  }

  // 4. Apply Smoothing (Low Pass Filter) BEFORE non-linear curve lookup
  // This prevents steep curve gradients from amplifying raw ADC noise
  float alpha = 1.0f;
  if (_config.smoothing > 0) {
    int s = constrain(_config.smoothing, 0, 98);
    alpha = 1.0f - (s / 100.0f);
  }

  if (!_filterInit) {
    _filteredInput = (float)inputScaled;
    _filterInit = true;
  } else {
    _filteredInput = (_filteredInput * (1.0f - alpha)) + ((float)inputScaled * alpha);
  }

  int smoothInput = (int)lroundf(constrain(_filteredInput, 0.0f, 1000.0f));

  // 5. Apply Curve
  // Curve points are 0..100 percentages. We interpolate between them.
  // curvePoints has 11 entries: 0%, 10%, ... 100% input
  int index = smoothInput / 100;
  int remainder = smoothInput % 100;

  if (index >= 10) {
    index = 9;
    remainder = 100;
  }

  int p1 = _config.curvePoints[index];
  int p2 = _config.curvePoints[index + 1];

  float valP1 = p1;
  float valP2 = p2;

  float interpolated = valP1 + ((valP2 - valP1) * (remainder / 100.0f));

  // 6. Apply Output Ceiling (Limiter)
  if (interpolated > _config.outputCeiling)
    interpolated = (float)_config.outputCeiling;

  // 7. Scale to Final Output 0-4095
  // Round, not truncate: truncation capped heavily smoothed pedals at 4090.
  _currentOutput = (int)lroundf(constrain(interpolated * 40.95f, 0.0f, 4095.0f));
}

int Pedal::getOutput() { return _currentOutput; }

int Pedal::getRaw() { return _currentRaw; }

void Pedal::setConfig(PedalConfig config) {
  _config = config;
  _effectiveMin = (float)_config.min;
  _effectiveMinInit = true;
}

PedalConfig Pedal::getConfig() { return _config; }

void Pedal::calibrateMin() {
  _config.min = _currentRaw;
  _effectiveMin = (float)_currentRaw;
  _effectiveMinInit = true;
}

void Pedal::calibrateMax() { _config.max = _currentRaw; }
