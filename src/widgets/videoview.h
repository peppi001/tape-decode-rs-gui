// Centre preview (plan §4.4, R5): paints the rendered frame with the picture
// layout, range, aspect and zoom options plus dropout/guide/message overlays.
#pragma once

#include <QFutureWatcher>
#include <QImage>
#include <QWidget>

#include "engine/frame.h"

class VideoView : public QWidget
{
    Q_OBJECT
public:
    enum class Picture { Frame, SplitFields, FirstField, SecondField, StretchedField };
    enum class Range { Active, Full };

    explicit VideoView(QWidget *parent = nullptr);
    ~VideoView() override;

    void setFrame(const FramePtr &frame, const QImage &image, const VideoParams &params);
    void clearFrame();
    void setComparisonEnabled(bool enabled);
    void setComparisonFrame(const FramePtr &frame, const QImage &image, double rfHz);
    void setComparisonStatus(const QString &status);
    bool hasComparisonFrame() const { return !m_beforeImage.isNull(); }
    double comparisonSplit() const { return m_comparisonSplit; }
    void setComparisonSplit(double fraction);
    static bool framesMatch(const FramePtr &a, const FramePtr &b, double rfHz);
    void setPicture(Picture p);
    void setRange(Range r);
    void setAspectCorrection(bool on);
    // Show 4:3 captures at 16:9 (with aspect correction), as an anamorphic export.
    void setWidescreen(bool on);
    // Black level as the export's colorlevels filter makes it: input level
    // `level` (0..255) becomes black and the rest is stretched; 0: unchanged.
    void setBlackLevel(int level);
    void setShowDropouts(bool on);
    void setShowGuides(bool on);
    void setZoom(double zoom); // 0 = fit
    // The marker for the line picked for the line scope (hidden while the scopes are).
    void setLineMarkerVisible(bool visible);
    // Move the marker to `frameLine` (0-based in the full frame; -1: none),
    // e.g. when the line is chosen in the line scope. Emits nothing.
    void setMarkedLine(int frameLine);
    // Message overlay, e.g. "No valid fields found at …"; `action`: a link
    // under it (messageActionClicked when clicked).
    void setMessage(const QString &message, const QString &action = QString());
    // Empty state (no capture open): an "Open RF Capture…" button and the
    // recent files (emptyClicked / recentFileClicked).
    void setEmptyState(bool empty);
    void setRecentFiles(const QStringList &files);

    Picture picture() const { return m_picture; }
    Range range() const { return m_range; }
    bool aspectCorrection() const { return m_aspect; }
    bool showDropouts() const { return m_dropouts; }
    bool showGuides() const { return m_guides; }
    // The image as laid out for display (before scaling), e.g. for screenshots.
    QImage composedImage() const;
    // Frame line under the cursor (for the line scope); -1 when none.
    int hoveredFrameLine() const { return m_hoverLine; }

signals:
    void comparisonSplitChanged(double fraction);
    void comparisonAvailabilityChanged(bool available);
    void frameLineHovered(int frameLine); // 0-based frame line in the full frame
    void frameLineClicked(int frameLine);
    // Clicked while nothing is shown (no capture open): offer to open one.
    void emptyClicked();
    void messageActionClicked();
    void recentFileClicked(const QString &path);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    QRect sourceRect() const;          // part of the woven frame shown (range)
    QImage layout() const;
    QImage layoutImage(const QImage &image) const;             // woven/split/single etc. of the shown range
    QRectF targetRect(const QSize &imageSize) const;
    int frameLineAt(const QPointF &pos) const;
    // Mapping between rows of layout() and frame lines for the picture mode:
    // the frame line shown on layout row `row` (-1: none, e.g. the gap
    // between split fields), and the layout rows [*row, *row + *rows) that
    // show `frameLine` (false when it is not shown).
    int frameLineOfRow(int row) const;
    bool rowsOfFrameLine(int frameLine, int *row, int *rows) const;
    void requestScaled(const QImage &img, const QSize &size, qreal dpr);
    void onScaled();
    void updateEmptyPanel();

    FramePtr m_frame;
    QImage m_image;
    QImage m_beforeImage;
    QString m_comparisonStatus;
    double m_comparisonSplit = 0.5;
    bool m_comparisonEnabled = false;
    bool m_dragComparison = false;
    VideoParams m_params;
    Picture m_picture = Picture::Frame;
    Range m_range = Range::Active;
    bool m_aspect = true;
    bool m_widescreen = false;
    int m_blackLevel = 0;
    bool m_dropouts = true;
    bool m_guides = false;
    double m_zoom = 0;
    QString m_message;
    QString m_messageAction;
    QRect m_actionRect; // where the action link was painted
    int m_hoverLine = -1;
    bool m_lineMarkerVisible = true;
    bool m_empty = true;
    QWidget *m_emptyPanel = nullptr;
    QWidget *m_recentBox = nullptr; // the "Recent" heading and one button per file
    mutable QImage m_layoutCache;
    mutable bool m_layoutDirty = true;
    // The laid-out picture scaled to the target's device pixels (worker thread).
    struct ScaleRequest
    {
        QImage image;
        QSize size;
        qreal dpr = 1;
    };
    QImage m_scaled;
    qint64 m_scaledKey = 0; // cacheKey() of the image m_scaled was made from
    QFutureWatcher<QImage> m_scaleWatcher;
    bool m_scaling = false;
    ScaleRequest m_scaleRunning, m_scalePending;
    bool m_hasScalePending = false;
};
