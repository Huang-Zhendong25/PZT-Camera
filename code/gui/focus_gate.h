#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <array>
#include <cstdlib>

// Feed once per new preview frame. No idle polling, image retention or motor I/O.
// A request is consumed exactly once. A fresh request replaces the previous one.
class FocusGate {
public:
    enum Decision { Wait, Ready, Expired };

    void request()
    {
        clock.start();
        stableSince = -1;
    }

    void cancel()
    {
        clock.invalidate();
        stableSince = -1;
    }

    bool pending() const { return clock.isValid(); }

    Decision feed(const QImage &frame)
    {
        if (!pending()) return Wait;
        const qint64 now = clock.elapsed();
        if (now >= 2500) {
            cancel();
            return Expired;
        }
        if (frame.width() < 3 || frame.height() < 3) {
            stableSince = -1;
            return Wait;
        }

        const Grid sample = luminance(frame);
        // Keep a fixed reference over the quiet window: comparing only successive
        // frames can let a slow continuous pan pass as a stationary scene.
        if (stableSince < 0 || size != frame.size() ||
            changed(sample, anchor) || changed(sample, previous)) {
            anchor = sample;
            size = frame.size();
            stableSince = now;
            frames = 1;
        } else {
            ++frames;
        }
        previous = sample;

        const qint64 quiet = now - stableSince;
        // At 25 fps use about nine frames. At 1–2 fps allow two matching
        // samples rather than requiring a burst the source cannot deliver.
        if (quiet < 320 || (frames < 3 && quiet < 480)) return Wait;
        cancel();
        return Ready;
    }

private:
    static constexpr int Columns = 32, Rows = 24, Count = Columns * Rows;
    using Grid = std::array<unsigned char, Count>;
    QElapsedTimer clock;
    qint64 stableSince = -1;
    QSize size;
    int frames = 0;
    Grid anchor{}, previous{};

    static Grid luminance(const QImage &frame)
    {
        Grid grid;
        // Sample 2x2 patches away from timestamp overlays. The common BGRX
        // path reads only 3072 pixels, with no whole-frame conversion.
        const bool rgb = frame.format() == QImage::Format_RGB32 ||
                         frame.format() == QImage::Format_ARGB32;
        for (int j = 0; j < Rows; ++j) {
            const int y = (j + 2) * (frame.height() - 2) / (Rows + 3);
            const auto *a = reinterpret_cast<const QRgb *>(frame.constScanLine(y));
            const auto *b = reinterpret_cast<const QRgb *>(frame.constScanLine(y + 1));
            for (int i = 0; i < Columns; ++i) {
                const int x = (i + 2) * (frame.width() - 2) / (Columns + 3);
                const int sum = rgb
                    ? qGray(a[x]) + qGray(a[x+1]) + qGray(b[x]) + qGray(b[x+1])
                    : qGray(frame.pixel(x,y)) + qGray(frame.pixel(x+1,y)) +
                      qGray(frame.pixel(x,y+1)) + qGray(frame.pixel(x+1,y+1));
                grid[j * Columns + i] = static_cast<unsigned char>((sum + 2) / 4);
            }
        }
        return grid;
    }

    static bool changed(const Grid &current, const Grid &base)
    {
        int total = 0, moving = 0, center = 0;
        for (int n = 0; n < Count; ++n) {
            // Absolute differences retain global exposure changes as well as
            // motion. Tolerate compression noise and isolated changing pixels.
            const int delta = std::abs(int(current[n]) - int(base[n]));
            total += delta;
            if (delta >= 16) {
                ++moving;
                const int x = n % Columns, y = n / Columns;
                if (x >= Columns/4 && x < 3*Columns/4 &&
                    y >= Rows/4 && y < 3*Rows/4) ++center;
            }
        }
        return total >= 6 * Count || moving * 100 >= 6 * Count ||
               center * 100 >= 4 * (Count / 4);
    }
};
