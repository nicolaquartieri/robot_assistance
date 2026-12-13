#pragma once
// Hardware-free eye renderer: draws TARS's face into any Adafruit_GFX-compatible 1-bit display.
// Each emotion is a "face preset" (eye size, corner radius, eyelid slopes, pupils, shape) that the
// renderer eases towards, plus a small per-emotion motion and an overlay symbol (tear, "?", "z", ...).
// Changing emotion closes the eyes for a moment so shape changes never visibly morph.
#include <math.h>
#include <stdint.h>
#include "emotion.h"

namespace eyes {

enum class Shape : uint8_t { Round, Arc, Heart };

struct Eye {
  float w, h, r;          // size and corner radius
  float lidIn, lidOut;    // top eyelid cut (px) at the inner / outer corner: slope = expression
  float lidBot;           // bottom eyelid pushed up in a dome (cheeks): smiling eyes
  float dx, dy;           // offset from the neutral position
  float pupil;            // dark pupil radius, 0 = solid eye
  Shape shape;            // Arc and Heart use w/h as their bounding box
};

struct Face {
  Eye l, r;
  float gap;
};

inline Eye mk(float w, float h, float r, float in, float out, float bot, float dx, float dy,
              float pupil, Shape s = Shape::Round) {
  return Eye{w, h, r, in, out, bot, dx, dy, pupil, s};
}

inline Face same(Eye e, float gap) { return Face{e, e, gap}; }

inline Face preset(Emotion e) {
  switch (e) {
    case Emotion::Happy:     return same(mk(36, 32, 12, 0, 0, 14, 0, -1, 0), 14);
    case Emotion::Sad:       return same(mk(32, 34, 9, 2, 16, 0, 0, 5, 0), 16);
    case Emotion::Angry:     return same(mk(36, 32, 5, 18, 2, 0, 0, 0, 0), 6);
    case Emotion::Curious:   return Face{mk(28, 30, 8, 0, 0, 0, -3, 2, 4), mk(38, 42, 11, 0, 0, 0, 3, -3, 6), 14};
    case Emotion::Confused:  return Face{mk(34, 38, 9, 0, 0, 0, -2, -3, 0), mk(28, 22, 8, 10, 10, 0, 2, 4, 0), 14};
    case Emotion::Thinking:  return Face{mk(34, 36, 9, 0, 0, 0, 10, -8, 0), mk(30, 30, 9, 11, 3, 0, 10, -8, 0), 14};
    case Emotion::Sleepy:    return same(mk(34, 34, 9, 17, 17, 0, 0, 5, 0), 14);
    case Emotion::Surprised: return same(mk(38, 46, 17, 0, 0, 0, 0, -2, 6), 10);
    case Emotion::Listening: return same(mk(36, 40, 11, 0, 0, 0, 0, 0, 0), 12);
    case Emotion::Laughing:  return same(mk(34, 16, 0, 0, 0, 0, 0, 0, 0, Shape::Arc), 14);
    case Emotion::Love:      return same(mk(34, 32, 0, 0, 0, 0, 0, 0, 0, Shape::Heart), 12);
    case Emotion::Wink:      return Face{mk(34, 34, 9, 0, 0, 10, 0, 0, 0), mk(30, 10, 0, 0, 0, 0, 0, 0, 0, Shape::Arc), 14};
    case Emotion::Smug:      return same(mk(34, 34, 8, 13, 13, 7, 6, 3, 0), 14);
    case Emotion::Skeptical: return Face{mk(34, 30, 8, 13, 3, 0, 0, 3, 0), mk(34, 42, 10, 0, 0, 0, 0, -4, 0), 14};
    case Emotion::Scared:    return same(mk(30, 44, 14, 0, 5, 0, 0, 0, 3), 16);
    case Emotion::Scanning:  return same(mk(38, 26, 6, 0, 0, 0, 0, 0, 0), 12);
    default:                 return same(mk(34, 36, 9, 0, 0, 0, 0, 0, 0), 14);
  }
}

inline void approach(float& cur, float tgt, float k) { cur += (tgt - cur) * k; }

inline void approach(Eye& c, const Eye& t, float k) {
  approach(c.w, t.w, k); approach(c.h, t.h, k); approach(c.r, t.r, k);
  approach(c.lidIn, t.lidIn, k); approach(c.lidOut, t.lidOut, k); approach(c.lidBot, t.lidBot, k);
  approach(c.dx, t.dx, k); approach(c.dy, t.dy, k); approach(c.pupil, t.pupil, k);
  c.shape = t.shape;
}

template <class D>
class Renderer {
 public:
  explicit Renderer(D& d) : d_(d) {}

  void begin(int w, int h) {
    W_ = w; H_ = h;
    emo_ = next_ = Emotion::Neutral;
    cur_ = tgt_ = preset(emo_);
    lid_ = 1.f;
    bornAt_ = 0;
    nextBlink_ = 1500;
    nextLook_ = 1000;
  }

  void set(Emotion e) {
    if (e == emo_ && !switching_) return;
    next_ = e;
    switching_ = true;
  }

  // Advance one animation step (call at a steady ~30 fps) and draw into the display buffer.
  void frame(uint32_t now) {
    stepLid(now);
    stepMotion(now);
    approach(cur_.l, tgt_.l, 0.35f);
    approach(cur_.r, tgt_.r, 0.35f);
    approach(cur_.gap, tgt_.gap, 0.35f);
    draw(now);
  }

 private:
  D& d_;
  int W_ = 128, H_ = 64;
  Emotion emo_ = Emotion::Neutral, next_ = Emotion::Neutral;
  bool switching_ = false, blinking_ = false;
  Face cur_, tgt_;
  float lid_ = 1.f;                     // 0 open .. 1 closed
  float lookX_ = 0, lookY_ = 0, lookTx_ = 0, lookTy_ = 0;
  uint32_t bornAt_ = 0, nextBlink_ = 0, nextLook_ = 0;
  uint32_t rng_ = 2463534242u;

  uint32_t rnd() { rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5; return rng_; }
  int rnd(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

  bool blinks() const { return emo_ != Emotion::Wink && cur_.l.shape == Shape::Round; }
  bool wanders() const { return emo_ == Emotion::Neutral; }

  void stepLid(uint32_t now) {
    if (!switching_ && !blinking_ && blinks() && now >= nextBlink_) {
      blinking_ = true;
      nextBlink_ = now + (emo_ == Emotion::Sleepy ? rnd(1800, 4000) : rnd(2200, 6000));
    }
    if (switching_ || blinking_) {
      lid_ += 0.5f;
      if (lid_ >= 1.f) {
        lid_ = 1.f;
        if (switching_) {
          emo_ = next_;
          tgt_ = preset(emo_);
          cur_ = tgt_;  // snap while closed: no visible morph between shapes
          bornAt_ = now;
          lookX_ = lookY_ = lookTx_ = lookTy_ = 0;
          switching_ = false;
        }
        blinking_ = false;
      }
    } else if (lid_ > 0.f) {
      lid_ -= 0.34f;
      if (lid_ < 0.f) lid_ = 0.f;
    }
  }

  void stepMotion(uint32_t now) {
    float jx = 0, jy = 0;
    const float t = (float)(now - bornAt_);
    switch (emo_) {
      case Emotion::Neutral:
        if (now >= nextLook_) {
          bool center = rnd(0, 99) < 40;
          lookTx_ = center ? 0 : rnd(-10, 10);
          lookTy_ = center ? 0 : rnd(-5, 5);
          nextLook_ = now + rnd(1800, 4500);
        }
        break;
      case Emotion::Scanning: jx = sinf(now / 260.f) * 10.f; break;
      case Emotion::Scared:   jx = rnd(-1, 1) * 1.5f; jy = rnd(-1, 1) * 1.0f; break;
      case Emotion::Laughing: jy = sinf(now / 55.f) * 3.f; break;
      case Emotion::Sleepy:   jy = sinf(now / 900.f) * 1.5f; break;
      case Emotion::Thinking: jx = sinf(now / 700.f) * 2.f; break;
      case Emotion::Confused: jx = sinf(now / 70.f) * 3.f * fmaxf(0.f, 1.f - t / 900.f); break;
      default: break;
    }
    approach(lookX_, lookTx_, 0.25f);
    approach(lookY_, lookTy_, 0.25f);
    jx_ = lookX_ + jx;
    jy_ = lookY_ + jy;
  }
  float jx_ = 0, jy_ = 0;

  // ---- drawing helpers (colour 1 = lit, 0 = dark) ----
  void drawHeart(float cx, float cy, float s) {
    const int r = (int)lroundf(s * 0.27f);
    const int x = (int)lroundf(cx), y = (int)lroundf(cy);
    d_.fillCircle(x - r, y - r / 2, r + 1, 1);
    d_.fillCircle(x + r, y - r / 2, r + 1, 1);
    d_.fillTriangle(x - 2 * r - 1, y - r / 2 + 2, x + 2 * r + 1, y - r / 2 + 2, x, y + (int)lroundf(s * 0.5f), 1);
  }

  void drawArc(float cx, float cy, float w, float h, float thick) {
    const int n = (int)lroundf(w);
    const float half = w / 2.f;
    for (int i = 0; i < n; i++) {
      float u = (i - half + 0.5f) / half;
      int top = (int)lroundf(cy - h / 2 + h * u * u);
      d_.drawFastVLine((int)lroundf(cx - half) + i, top, (int)lroundf(thick), 1);
    }
  }

  void drawEye(const Eye& e, float cx, float cy, bool left, float pulse) {
    if (e.shape == Shape::Heart) { drawHeart(cx, cy, e.w * pulse); return; }
    if (e.shape == Shape::Arc) { drawArc(cx, cy, e.w, e.h, e.h > 12 ? 8.f : 6.f); return; }

    const float w = e.w * pulse;
    const float hFull = e.h * pulse;
    float h = hFull * (1.f - lid_) + 2.f * lid_;
    if (h < 2.f) h = 2.f;
    const float s = h / hFull;  // lids shrink along with a blink
    const int x = (int)lroundf(cx - w / 2), y = (int)lroundf(cy - h / 2);
    const int iw = (int)lroundf(w), ih = (int)lroundf(h);
    int rad = (int)lroundf(e.r);
    if (rad > ih / 2) rad = ih / 2;
    if (rad > iw / 2) rad = iw / 2;
    d_.fillRoundRect(x, y, iw, ih, rad, 1);

    const int cutL = (int)lroundf((left ? e.lidOut : e.lidIn) * s);
    const int cutR = (int)lroundf((left ? e.lidIn : e.lidOut) * s);
    if (cutL > 0 || cutR > 0) {
      d_.fillTriangle(x - 1, y - 1, x + iw, y - 1, x + iw, y + cutR - 1, 0);
      d_.fillTriangle(x - 1, y - 1, x + iw, y + cutR - 1, x - 1, y + cutL - 1, 0);
    }
    const float bot = e.lidBot * s;
    if (bot > 0.5f) {  // dome: the lower lid rises in the middle, giving the smiling "^" eye
      const float k = bot * 0.9f;
      for (int i = 0; i < iw; i++) {
        float u = (i - iw / 2.f + 0.5f) / (iw / 2.f);
        int top = (int)lroundf(y + ih - bot + k * u * u);
        if (top < y + ih) d_.drawFastVLine(x + i, top, y + ih - top + 1, 0);
      }
    }
    if (e.pupil > 0.5f && lid_ < 0.5f) {
      d_.fillCircle((int)lroundf(cx + (jx_ * 0.3f)), (int)lroundf(cy + (jy_ * 0.3f)), (int)lroundf(e.pupil), 0);
    }
  }

  void sparkle(int x, int y, int r) {
    d_.drawFastHLine(x - r, y, 2 * r + 1, 1);
    d_.drawFastVLine(x, y - r, 2 * r + 1, 1);
  }

  void glyph(int x, int y, char c, int size) { d_.drawChar(x, y, c, 1, 0, size); }

  void overlay(uint32_t now, float lcx, float lcy, float rcx, float rcy) {
    const float t = (float)(now - bornAt_);
    switch (emo_) {
      case Emotion::Sad: {  // slow tear running down from the outer corner of the left eye
        float p = fmodf(t, 1800.f) / 1800.f;
        int x = (int)lroundf(lcx - cur_.l.w / 2 + 6), y0 = (int)lroundf(lcy + cur_.l.h / 2) + 1;
        int y = y0 + (int)(p * 14);
        if (p < 0.9f) { d_.fillCircle(x, y + 2, 2, 1); d_.fillTriangle(x - 2, y + 2, x + 2, y + 2, x, y - 3, 1); }
        break;
      }
      case Emotion::Scared: {  // cold sweat sliding down from the top corner
        float p = fmodf(t, 1200.f) / 1200.f;
        int x = (int)lroundf(rcx + cur_.r.w / 2) + 2, y = (int)lroundf(rcy - cur_.r.h / 2) + (int)(p * 16);
        d_.fillCircle(x, y + 2, 2, 1);
        d_.fillTriangle(x - 2, y + 2, x + 2, y + 2, x, y - 3, 1);
        break;
      }
      case Emotion::Curious:
        glyph(W_ - 16, 2 + (int)(sinf(now / 300.f) * 1.5f), '?', 2);
        break;
      case Emotion::Confused:
        glyph(4, 2 + (int)(sinf(now / 150.f) * 1.5f), '?', 2);
        break;
      case Emotion::Surprised:
        glyph(W_ - 14, 4, '!', 3);
        break;
      case Emotion::Thinking:
        for (int i = 0; i < 3; i++) {
          bool on = ((int)(now / 350) % 4) > i;
          d_.fillCircle(W_ - 22 + i * 8, H_ - 7, on ? 3 : 1, 1);
        }
        break;
      case Emotion::Sleepy:
        for (int i = 0; i < 2; i++) {
          float p = fmodf(t + i * 1200.f, 2400.f) / 2400.f;
          glyph(W_ - 26 + (int)(p * 10) + i * 6, 26 - (int)(p * 22), i ? 'Z' : 'z', i ? 2 : 1);
        }
        break;
      case Emotion::Love:
        for (int i = 0; i < 2; i++) {
          float p = fmodf(t + i * 700.f, 1400.f) / 1400.f;
          drawHeart(i ? W_ - 10.f : 10.f, 24.f - p * 20.f, 9.f);
        }
        break;
      case Emotion::Wink:
        sparkle(W_ - 12, 12, 4 + (int)(fabsf(sinf(now / 200.f)) * 2));
        break;
      case Emotion::Scanning: {  // a dark scan line sweeps down through the eyes
        int y = (int)(fabsf(fmodf(t, 1100.f) / 550.f - 1.f) * (H_ - 2));
        d_.drawFastHLine(0, y, W_, 0);
        d_.drawFastHLine(0, y + 1, W_, 0);
        break;
      }
      case Emotion::Listening:  // little level meter: "I'm hearing you"
        for (int i = 0; i < 5; i++) {
          int h = 2 + (int)((sinf(now / 120.f + i * 1.9f) + 1.f) * 3.f);
          d_.fillRect(W_ / 2 - 14 + i * 6, H_ - 1 - h, 3, h, 1);
        }
        break;
      case Emotion::Laughing: {  // tears of laughter flying out
        float p = fmodf(t, 500.f) / 500.f;
        int dy = (int)(p * 8);
        d_.fillCircle((int)lroundf(lcx - cur_.l.w / 2) - 3, (int)lroundf(lcy) + 6 + dy, 2, 1);
        d_.fillCircle((int)lroundf(rcx + cur_.r.w / 2) + 3, (int)lroundf(rcy) + 6 + dy, 2, 1);
        break;
      }
      default: break;
    }
  }

  void draw(uint32_t now) {
    d_.fillScreen(0);
    float pulse = 1.f;
    const float t = (float)(now - bornAt_);
    if (emo_ == Emotion::Love) pulse = 1.f + 0.10f * sinf(now / 180.f);
    else if (emo_ == Emotion::Listening) pulse = 1.f + 0.04f * sinf(now / 220.f);
    else if (emo_ == Emotion::Surprised) pulse = 1.f + 0.18f * fmaxf(0.f, 1.f - t / 350.f);  // pop

    const float total = cur_.l.w + cur_.gap + cur_.r.w;
    const float x0 = (W_ - total) / 2.f;
    const float lcx = x0 + cur_.l.w / 2 + cur_.l.dx + jx_, lcy = H_ / 2.f + cur_.l.dy + jy_;
    const float rcx = x0 + cur_.l.w + cur_.gap + cur_.r.w / 2 + cur_.r.dx + jx_, rcy = H_ / 2.f + cur_.r.dy + jy_;
    drawEye(cur_.l, lcx, lcy, true, pulse);
    drawEye(cur_.r, rcx, rcy, false, pulse);
    overlay(now, lcx, lcy, rcx, rcy);
  }
};

}  // namespace eyes
