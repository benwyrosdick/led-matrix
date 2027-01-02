#pragma once
// The scoring sounds, made from scratch so they take no storage. Their timing
// follows the animations in face.h.
#include <math.h>
#include "face.h"

const int SOUND_RATE = 16000;  // samples per second

// Lets through the part of a sound around one pitch
class Bandpass {
 public:
  Bandpass(float pitch, float narrowness) {
    float w = 2 * (float)M_PI * pitch / SOUND_RATE, alpha = sinf(w) / (2 * narrowness), a0 = 1 + alpha;
    b = alpha / a0;
    a1 = -2 * cosf(w) / a0;
    a2 = (1 - alpha) / a0;
  }
  float next(float x) {
    float y = b * (x - x2) - a1 * y1 - a2 * y2;
    x2 = x1;
    x1 = x;
    y2 = y1;
    return y1 = y;
  }

 private:
  float b, a1, a2, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
};

// A buzzy tone, with its sharp edge rounded so it doesn't whistle
struct Buzz {
  float phase = 0, step = 0;  // cycles, and cycles per sample
  void pitch(float hz) { step = hz / SOUND_RATE; }
  float next() {
    phase += step;
    if (phase >= 1) phase -= 1;
    float y = 2 * phase - 1;
    if (phase < step) {
      float d = phase / step;
      y -= 2 * d - d * d - 1;
    } else if (phase > 1 - step) {
      float d = (phase - 1) / step;
      y -= d * d + 2 * d + 1;
    }
    return y;
  }
};

class ScoreSound {
 public:
  explicit ScoreSound(Celebration::Kind kind) : kind(kind) {
    scored = CELEBRATION_STYLES[kind].action / 1000.0f;
    swishAt = scored * SHOT_ARRIVES;
    hitAt = scored * BAT_HITS;
    seconds = CELEBRATION_STYLES[kind].total / 1000.0f - 0.5f;  // over before the next animation
    for (Fan &f : fans) f.age = -chance() * 0.3f;
    static const float HORN[] = {415, 418, 523, 526, 622, 626};
    for (int i = 0; i < 6; i++) horn[i].pitch(HORN[i]);
  }

  // The sound t seconds in, from -1 to 1. Call once for every sample.
  float next() {
    float t = (float)sample / SOUND_RATE, after = t - scored, out = 0;
    sample++;
    switch (kind) {
      case Celebration::TOUCHDOWN:  // the crowd rises with the run, then roars with the horn
        out = crowd(std::max(0.45f * during(t, 0, scored, scored + 0.1f, 0.1f), during(after, -0.1f, 0.3f, 1.2f, 1.3f)));
        out += blast(0.5f * (during(after, 0, 0.02f, 0.22f, 0.06f) + during(after, 0.34f, 0.02f, 0.56f, 0.06f) + during(after, 0.68f, 0.02f, 1.5f, 0.2f)), after);
        break;
      case Celebration::FIELD_GOAL:
        out = kick(t) + crowd(std::max(0.2f * during(t, 0.2f, 1, scored + 0.1f, 0.1f), 0.85f * during(after, -0.1f, 0.3f, 0.7f, 1.2f)));
        out += blast(0.45f * during(after, 0, 0.02f, 0.7f, 0.15f), after);
        break;
      case Celebration::EXTRA_POINT:
        out = kick(t) + crowd(0.5f * during(after, -0.1f, 0.2f, 0.3f, 0.7f));
        break;
      case Celebration::TWO_POINTS:
        out = crowd(std::max(0.35f * during(t, 0, scored, scored + 0.1f, 0.1f), 0.75f * during(after, -0.1f, 0.2f, 0.3f, 0.7f)));
        break;
      case Celebration::FREE_THROW:
        out = swish(t - swishAt);
        break;
      case Celebration::TWO_POINTER:
        out = swish(t - swishAt) + bell(after, 784) + bell(after - 0.12f, 1047);
        break;
      case Celebration::THREE_POINTER:
        out = swish(t - swishAt) + bell(after, 784) + bell(after - 0.12f, 988) + bell(after - 0.24f, 1175);
        out += crowd(0.65f * during(after, 0, 0.3f, 0.5f, 0.8f));
        break;
      case Celebration::HOME_RUN:  // the crowd rises with the ball
      case Celebration::GRAND_SLAM:
        out = crack(t - hitAt) + crowd(std::max(0.5f * during(t, hitAt + 0.1f, scored - hitAt, scored + 0.1f, 0.1f), during(after, -0.1f, 0.3f, seconds - scored - 1.8f, 1.2f)));
        out += blast(0.45f * (during(after, 0, 0.02f, 0.9f, 0.2f) + (kind == Celebration::GRAND_SLAM ? during(after, 1.2f, 0.02f, 1.8f, 0.15f) : 0)), after);
        break;
    }
    return tanhf(out * 1.3f) * during(t, 0, 0.01f, seconds - 0.6f, 0.6f);
  }
  bool done() const { return sample >= seconds * SOUND_RATE; }

 private:
  // Someone in the crowd, who yells, takes a breath and maybe yells again
  struct Fan {
    Buzz buzz;
    float age = 0, length = 0;  // of this yell, in seconds; below 0 is the wait before it
    float hz = 0, loud = 0, level = 0, step = 0;
    int mouth = 0;
  };
  Celebration::Kind kind;
  float scored, swishAt, hitAt, seconds;  // when the points go up, the ball goes in, the bat hits it, and it's over
  int sample = 0;
  uint32_t seed = 2463534242;
  static const int FANS = 28;
  Fan fans[FANS];
  float claps = 0, murmur = 0;
  Buzz horn[6];
  Bandpass mouths[3][2] = {{{480, 3}, {900, 4}}, {{780, 3}, {1250, 4}}, {{620, 3}, {1900, 4}}};  // "oh", "ah" and "eh"
  Bandpass far{1000, 0.7f}, hands{1700, 1}, net{3200, 0.9f}, bellMouth{1300, 0.6f};

  float noise() {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (int32_t)seed / 2147483648.0f;
  }

  float chance() { return (noise() + 1) / 2; }  // 0 to 1

  // 0 to 1: goes up from start, stays until end, then fades away
  static float during(float t, float start, float rise, float end, float fall) {
    if (t <= start || t >= end + fall) return 0;
    if (t < start + rise) return (t - start) / rise;
    if (t <= end) return 1;
    float left = 1 - (t - end) / fall;
    return left * left;
  }

  // excitement from 0 to 1 decides how many people are yelling, and how high,
  // rather than how loud each one is. Everyone starts and stops on their own.
  float crowd(float excitement) {
    const int EVERY = 64;  // samples between changes to each voice
    if (sample % EVERY == 1) {
      for (Fan &f : fans) {
        f.age += (float)EVERY / SOUND_RATE;
        if (f.age >= f.length) {
          f.length = 0;
          f.age = -0.03f - 0.2f * chance();
          if (&f - fans < excitement * FANS) {  // some only join in when it gets exciting
            f.length = 0.35f + 0.8f * chance();
            f.hz = (170 + 260 * chance()) * (1 + 0.5f * excitement);
            f.loud = 0.4f + 0.6f * chance();
            f.mouth = chance() > excitement ? 0 : 1 + (chance() > 0.6f);  // calm people say "oh"
          }
        }
        float level = 0;
        if (f.age > 0) {
          float arc = sinf((float)M_PI * f.age / f.length);  // up, then back down
          f.buzz.pitch(f.hz * (0.85f + 0.35f * arc));
          level = f.loud * std::min(1.0f, arc * 2);
        }
        f.step = (level - f.level) / EVERY;
      }
      murmur += ((0.6f + 0.4f * chance()) * excitement * excitement - murmur) * 0.05f;
    }
    float said[3] = {0, 0, 0};
    for (Fan &f : fans) {
      f.level += f.step;
      if (f.level > 0.001f) said[f.mouth] += f.buzz.next() * f.level;
    }
    float out = 0;
    for (int i = 0; i < 3; i++) out += mouths[i][0].next(said[i]) + 0.8f * mouths[i][1].next(said[i]);
    if (chance() * SOUND_RATE < 45 * excitement) claps = 0.5f + 0.5f * chance();
    claps *= 0.992f;
    return out * 0.3f + far.next(noise()) * 0.9f * murmur + hands.next(noise()) * 0.8f * claps;
  }

  float blast(float level, float after) {
    if (after < 0 || after > 2) return 0;
    float all = 0;
    for (Buzz &b : horn) all += b.next();
    return bellMouth.next(all) * 0.45f * level;
  }

  float kick(float t) {
    if (t > 0.3f) return 0;
    return sinf(2 * (float)M_PI * (160 * t + 12 * (1 - expf(-t * 25)))) * expf(-t * 18) + noise() * 0.5f * expf(-t * 150);
  }

  float crack(float t) {  // of a wooden bat
    if (t < 0 || t > 0.2f) return 0;
    return (sinf(2 * (float)M_PI * 1150 * t) + 0.6f * sinf(2 * (float)M_PI * 1830 * t)) * expf(-t * 55) + noise() * 0.8f * expf(-t * 220);
  }

  float swish(float t) {
    float hiss = net.next(noise());
    return hiss * (1.4f * during(t, 0, 0.03f, 0.06f, 0.3f) + 0.7f * during(t, 0.12f, 0.04f, 0.18f, 0.2f));
  }

  static float bell(float t, float hz) {
    if (t <= 0 || t > 1.5f) return 0;
    float turns = hz * t, w = 2 * (float)M_PI * (turns - (int)turns);  // sinf is slow for big numbers
    return (sinf(w) + 0.3f * sinf(2 * w)) * 0.35f * expf(-t * 5) * std::min(1.0f, t * 200);
  }
};
