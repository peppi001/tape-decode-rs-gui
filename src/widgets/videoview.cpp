#include "widgets/videoview.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <QPainter>
#include <QWheelEvent>

#include <cmath>
#include <algorithm>

namespace {
// Default active frame lines as tbc-chroma-decoder uses them.
void activeLines(const VideoParams &p, int *first, int *last)
{
    const bool is525 = p.fieldHeight < 290;
    *first = is525 ? 40 : 44;
    *last = is525 ? 525 : 620;
    *last = std::min(*last, p.fieldHeight * 2);
}
} // namespace

VideoView::VideoView(QWidget *parent) : QWidget(parent)
{
    setMouseTracking(true);
    setMinimumSize(320, 240);
    // Takes the keyboard focus (on click, and from the window at start), so
    // the single-key commands do not end up in a text field.
    setFocusPolicy(Qt::ClickFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    connect(&m_scaleWatcher, &QFutureWatcher<QImage>::finished, this, &VideoView::onScaled);

    // Empty state: drawn on the dark picture background, so its colours are fixed.
    m_emptyPanel = new QWidget(this);
    m_emptyPanel->setObjectName(QStringLiteral("emptyPanel"));
    m_emptyPanel->setStyleSheet(QStringLiteral(
        "#emptyPanel QLabel { color: #9a9a9a; }"
        "#emptyPanel QLabel#emptyTitle { color: #e6e6e6; }"
        "#emptyPanel QLabel#recentHeading { color: #9a9a9a; font-weight: bold; }"
        "#emptyPanel QPushButton#openButton { color: white; background: #2f6fd0; border: 1px solid #3c7de0;"
        "  border-radius: 6px; padding: 7px 22px; }"
        "#emptyPanel QPushButton#openButton:hover { background: #3a7ce0; }"
        "#emptyPanel QPushButton#openButton:pressed { background: #285fb3; }"
        "#emptyPanel QPushButton#openButton:focus { border: 1px solid #a9c8ff; }"
        "#emptyPanel QPushButton#recentItem { background: transparent; border: 1px solid transparent; border-radius: 5px;"
        "  text-align: left; padding: 0; }"
        "#emptyPanel QPushButton#recentItem:hover { background: #333333; }"
        "#emptyPanel QPushButton#recentItem:focus { border: 1px solid #4a7fd0; }"
        "#emptyPanel QLabel#recentName { color: #dcdcdc; }"
        "#emptyPanel QLabel#recentDir { color: #8c8c8c; }"));
    auto *l = new QVBoxLayout(m_emptyPanel);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(10);
    auto *title = new QLabel(tr("No capture open"));
    title->setObjectName(QStringLiteral("emptyTitle"));
    QFont tf = title->font();
    tf.setPointSizeF(tf.pointSizeF() * 1.5);
    title->setFont(tf);
    title->setAlignment(Qt::AlignCenter);
    l->addWidget(title);
    auto *open = new QPushButton(tr("Open RF Capture…"));
    open->setObjectName(QStringLiteral("openButton"));
    open->setCursor(Qt::PointingHandCursor);
    QFont of = open->font();
    of.setPointSizeF(of.pointSizeF() * 1.1);
    open->setFont(of);
    connect(open, &QPushButton::clicked, this, &VideoView::emptyClicked);
    auto *openRow = new QHBoxLayout;
    openRow->addStretch();
    openRow->addWidget(open);
    openRow->addStretch();
    l->addLayout(openRow);
    auto *hint = new QLabel(tr("or drop an RF capture or project file here"));
    hint->setAlignment(Qt::AlignCenter);
    l->addWidget(hint);
    m_recentBox = new QWidget;
    auto *rl = new QVBoxLayout(m_recentBox);
    rl->setContentsMargins(0, 14, 0, 0);
    rl->setSpacing(2);
    l->addWidget(m_recentBox);
    m_recentBox->hide();
    updateEmptyPanel();
}

void VideoView::setEmptyState(bool empty)
{
    if (m_empty == empty)
        return;
    m_empty = empty;
    updateEmptyPanel();
    update();
}

void VideoView::setRecentFiles(const QStringList &files)
{
    auto *l = static_cast<QVBoxLayout *>(m_recentBox->layout());
    while (QLayoutItem *item = l->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    if (!files.isEmpty()) {
        auto *heading = new QLabel(tr("Recent"));
        heading->setObjectName(QStringLiteral("recentHeading"));
        heading->setContentsMargins(9, 0, 0, 2);
        l->addWidget(heading);
    }
    for (const QString &f : files) {
        const QFileInfo fi(f);
        auto *b = new QPushButton;
        b->setObjectName(QStringLiteral("recentItem"));
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(QDir::toNativeSeparators(f));
        b->setAccessibleName(tr("Open Recent: %1").arg(fi.fileName()));
        b->setAccessibleDescription(QDir::toNativeSeparators(f));
        auto *bl = new QHBoxLayout(b);
        bl->setContentsMargins(8, 4, 8, 4);
        bl->setSpacing(16);
        auto *name = new QLabel(fi.fileName());
        name->setObjectName(QStringLiteral("recentName"));
        auto *dir = new QLabel;
        dir->setObjectName(QStringLiteral("recentDir"));
        const QString d = QDir::toNativeSeparators(fi.absolutePath());
        dir->setText(dir->fontMetrics().elidedText(d, Qt::ElideMiddle, 240));
        for (QLabel *lab : {name, dir})
            lab->setAttribute(Qt::WA_TransparentForMouseEvents);
        bl->addWidget(name);
        bl->addStretch(1);
        bl->addWidget(dir);
        b->setMinimumHeight(name->sizeHint().height() + 10);
        b->setMinimumWidth(bl->sizeHint().width());
        connect(b, &QPushButton::clicked, this, [this, f] { emit recentFileClicked(f); });
        l->addWidget(b);
    }
    m_recentBox->setVisible(!files.isEmpty());
    updateEmptyPanel();
}

void VideoView::updateEmptyPanel()
{
    const bool show = m_empty && m_image.isNull() && m_message.isEmpty();
    m_emptyPanel->setVisible(show);
    if (!show)
        return;
    const QSize hint = m_emptyPanel->sizeHint();
    const int w = std::min(std::max(hint.width(), 420), std::max(200, width() - 40));
    const int h = std::min(hint.height(), std::max(100, height() - 20));
    m_emptyPanel->setGeometry((width() - w) / 2, std::max(10, (height() - h) / 2 - 20), w, h);
}

void VideoView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateEmptyPanel();
}

VideoView::~VideoView()
{
    m_scaleWatcher.waitForFinished();
}

void VideoView::requestScaled(const QImage &img, const QSize &size, qreal dpr)
{
    const ScaleRequest req{img, size, dpr};
    if (m_scaling) {
        m_scalePending = req; // replaces an older waiting request
        m_hasScalePending = true;
        return;
    }
    m_scaling = true;
    m_scaleRunning = req;
    m_scaleWatcher.setFuture(QtConcurrent::run([req] {
        const QImage src = req.image.format() == QImage::Format_RGB32 ? req.image : req.image.convertToFormat(QImage::Format_RGB32);
        QImage out = src.size() == req.size ? src : src.scaled(req.size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        out.setDevicePixelRatio(req.dpr);
        return out;
    }));
}

void VideoView::onScaled()
{
    m_scaling = false;
    m_scaled = m_scaleWatcher.result();
    m_scaledKey = m_scaleRunning.image.cacheKey();
    m_scaleRunning = ScaleRequest{};
    if (m_hasScalePending) {
        m_hasScalePending = false;
        const ScaleRequest req = m_scalePending;
        m_scalePending = ScaleRequest{};
        // Still the shown picture, and not the one just scaled?
        const bool done = req.image.cacheKey() == m_scaledKey && req.size == m_scaled.size()
            && qFuzzyCompare(req.dpr, m_scaled.devicePixelRatio());
        if (!done && req.image.cacheKey() == m_layoutCache.cacheKey())
            requestScaled(req.image, req.size, req.dpr);
    }
    update();
}

void VideoView::setFrame(const FramePtr &frame, const QImage &image, const VideoParams &params)
{
    m_frame = frame;
    m_image = image;
    const bool hadComparison=hasComparisonFrame();
    m_beforeImage = QImage();
    if(hadComparison) emit comparisonAvailabilityChanged(false);
    m_params = params;
    m_layoutDirty = true;
    updateEmptyPanel();
    update();
}

void VideoView::clearFrame()
{
    m_frame.reset();
    m_image = QImage();
    const bool hadComparison=hasComparisonFrame();
    m_beforeImage = QImage();
    if(hadComparison) emit comparisonAvailabilityChanged(false);
    m_layoutDirty = true;
    updateEmptyPanel();
    update();
}

bool VideoView::framesMatch(const FramePtr &a, const FramePtr &b, double rfHz)
{
    if (!a || !b || !a->first || !b->first || bool(a->second)!=bool(b->second))
        return false;
    // Allow at most one TV line of sync-detection jitter, never a different field.
    const quint64 tolerance = quint64(std::max(0.0, rfHz * 0.000064));
    auto match = [tolerance](const FieldPtr &x, const FieldPtr &y) {
        const quint64 delta = x->fileLoc > y->fileLoc ? x->fileLoc - y->fileLoc : y->fileLoc - x->fileLoc;
        return delta <= tolerance && x->isFirstField == y->isFirstField;
    };
    return match(a->first, b->first) && (!a->second || match(a->second, b->second));
}

void VideoView::setComparisonSplit(double fraction)
{
    const double next=std::clamp(fraction,0.0,1.0);
    if (next==m_comparisonSplit) return;
    m_comparisonSplit=next;
    emit comparisonSplitChanged(next);
    update();
}

void VideoView::setComparisonEnabled(bool enabled)
{
    m_comparisonEnabled = enabled;
    const bool hadComparison=hasComparisonFrame();
    m_beforeImage = QImage();
    if(hadComparison) emit comparisonAvailabilityChanged(false);
    m_dragComparison = false;
    m_comparisonStatus.clear();
    unsetCursor();
    update();
}

void VideoView::setComparisonFrame(const FramePtr &frame, const QImage &image, double rfHz)
{
    const bool hadComparison=hasComparisonFrame();
    if (m_comparisonEnabled && frame && m_frame && !image.isNull() && image.size() == m_image.size()
        && (frame == m_frame || framesMatch(m_frame, frame, rfHz))) {
        m_beforeImage = image;
        m_comparisonStatus.clear();
    } else {
        m_beforeImage = QImage();
    }
    if(hadComparison!=hasComparisonFrame()) emit comparisonAvailabilityChanged(hasComparisonFrame());
    update();
}

void VideoView::setComparisonStatus(const QString &status)
{
    const bool hadComparison=hasComparisonFrame();
    m_beforeImage = QImage();
    if(hadComparison) emit comparisonAvailabilityChanged(false);
    m_comparisonStatus = status;
    update();
}

void VideoView::setPicture(Picture p)
{
    m_picture = p;
    m_layoutDirty = true;
    update();
}

void VideoView::setRange(Range r)
{
    m_range = r;
    m_layoutDirty = true;
    update();
}

void VideoView::setAspectCorrection(bool on)
{
    m_aspect = on;
    update();
}

void VideoView::setWidescreen(bool on)
{
    m_widescreen = on;
    update();
}

void VideoView::setBlackLevel(int level)
{
    level = std::clamp(level, 0, 254);
    if (level == m_blackLevel)
        return;
    m_blackLevel = level;
    m_layoutDirty = true;
    update();
}

void VideoView::setShowDropouts(bool on)
{
    m_dropouts = on;
    update();
}

void VideoView::setShowGuides(bool on)
{
    m_guides = on;
    update();
}

void VideoView::setLineMarkerVisible(bool visible)
{
    if (visible == m_lineMarkerVisible)
        return;
    m_lineMarkerVisible = visible;
    update();
}

void VideoView::setZoom(double zoom)
{
    m_zoom = zoom;
    update();
}

void VideoView::setMessage(const QString &message, const QString &action)
{
    if (m_message == message && m_messageAction == action)
        return;
    m_message = message;
    m_messageAction = message.isEmpty() ? QString() : action;
    if (m_messageAction.isEmpty()) {
        m_actionRect = QRect();
        unsetCursor();
    }
    updateEmptyPanel();
    update();
}

QRect VideoView::sourceRect() const
{
    if (m_image.isNull())
        return {};
    if (m_range == Range::Full || !m_params.isValid())
        return m_image.rect();
    int first, last;
    activeLines(m_params, &first, &last);
    const int x0 = std::clamp(m_params.activeVideoStart, 0, m_image.width() - 1);
    const int x1 = std::clamp(m_params.activeVideoEnd, x0 + 1, m_image.width());
    return QRect(x0, first, x1 - x0, std::max(1, last - first));
}

QImage VideoView::layout() const
{
    if (m_layoutDirty) {
        m_layoutDirty = false;
        m_layoutCache = layoutImage(m_image);
    }
    return m_layoutCache;
}

QImage VideoView::layoutImage(const QImage &image) const
{
    if (image.isNull())
        return {};
    const QRect src = sourceRect();
    QImage woven = image.copy(src);
    if (m_blackLevel > 0) {
        // colorlevels=rimin=N/255 (…): out = (in - N) / (255 - N) * 255.
        if (woven.format() != QImage::Format_RGB888 && woven.format() != QImage::Format_Grayscale8)
            woven = woven.convertToFormat(QImage::Format_RGB888);
        uchar lut[256];
        const double scale = 255.0 / (255 - m_blackLevel);
        for (int v = 0; v < 256; ++v)
            lut[v] = uchar(std::clamp(int(std::lround((v - m_blackLevel) * scale)), 0, 255));
        const int bytes = woven.width() * (woven.format() == QImage::Format_RGB888 ? 3 : 1);
        for (int y = 0; y < woven.height(); ++y) {
            uchar *line = woven.scanLine(y);
            for (int x = 0; x < bytes; ++x)
                line[x] = lut[line[x]];
        }
    }
    if (m_picture == Picture::Frame) {
        return woven;
    }
    // Lines of the first field are the even frame lines of the full frame.
    const int parityFirst = src.top() % 2 == 0 ? 0 : 1;
    const int h = woven.height();
    auto fieldImage = [&](int parity) {
        const int lines = (h - parity + 1) / 2;
        QImage out(woven.width(), std::max(1, lines), woven.format());
        for (int y = 0; y < lines; ++y) {
            const int srcLine = y * 2 + parity;
            if (srcLine < h)
                memcpy(out.scanLine(y), woven.constScanLine(srcLine), size_t(std::min(out.bytesPerLine(), woven.bytesPerLine())));
        }
        return out;
    };
    QImage result;
    const QImage f1 = fieldImage(parityFirst);
    const QImage f2 = fieldImage(1 - parityFirst);
    switch (m_picture) {
    case Picture::SplitFields: {
        QImage out(woven.width(), f1.height() + f2.height() + 4, woven.format());
        out.fill(Qt::darkGray);
        QPainter p(&out);
        p.drawImage(0, 0, f1);
        p.drawImage(0, f1.height() + 4, f2);
        result = out;
        break;
    }
    case Picture::FirstField:
        result = f1;
        break;
    case Picture::SecondField:
        result = f2;
        break;
    case Picture::StretchedField:
        result = f1.scaled(f1.width(), f1.height() * 2, Qt::IgnoreAspectRatio, Qt::FastTransformation);
        break;
    default:
        result = woven;
    }
    return result;
}

QImage VideoView::composedImage() const
{
    return layout();
}

QRectF VideoView::targetRect(const QSize &imageSize) const
{
    if (imageSize.isEmpty())
        return {};
    double w = imageSize.width(), h = imageSize.height();
    if (m_aspect && m_params.isValid()) {
        int first, last;
        activeLines(m_params, &first, &last);
        const double activeW = std::max(1, m_params.activeVideoEnd - m_params.activeVideoStart);
        const double activeH = last - first;
        const double dar = m_widescreen || m_params.isWidescreen ? 16.0 / 9.0 : 4.0 / 3.0;
        const double par = (dar * activeH) / activeW; // pixel aspect ratio of the frame
        double lineScale = 1.0;
        if (m_picture == Picture::FirstField || m_picture == Picture::SecondField)
            lineScale = 2.0;
        w = w * par;
        h = h * lineScale;
    }
    double scale;
    if (m_zoom > 0)
        scale = m_zoom;
    else
        scale = std::min(width() / w, height() / h);
    const double tw = w * scale, th = h * scale;
    return QRectF((width() - tw) / 2, (height() - th) / 2, tw, th);
}

void VideoView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const QImage img = layout();
    QRectF target = targetRect(img.size());
    {
        // Background around the picture only (the picture is opaque).
        QRegion bg(rect());
        if (!img.isNull())
            bg -= QRect(QPoint(int(std::ceil(target.left())), int(std::ceil(target.top()))),
                        QPoint(int(std::floor(target.right())) - 1, int(std::floor(target.bottom())) - 1));
        for (const QRect &r : bg)
            p.fillRect(r, QColor(24, 24, 24));
    }
    if (!img.isNull()) {
        // The picture is scaled to the target's device pixels once per
        // picture and size, on a worker thread (newest request wins), and
        // cached: repaints (window activation, overlays, hover) only blit it.
        const qreal dpr = devicePixelRatioF();
        const QRect dev(qRound(target.left() * dpr), qRound(target.top() * dpr), std::max(1, qRound(target.width() * dpr)),
                        std::max(1, qRound(target.height() * dpr)));
        target = QRectF(dev.left() / dpr, dev.top() / dpr, dev.width() / dpr, dev.height() / dpr);
        if (m_comparisonEnabled && !m_beforeImage.isNull()) {
            // Do not display a delayed scaled picture next to a different frame.
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.drawImage(target, img);
            const QImage a = layoutImage(m_beforeImage);
            const double x = target.left() + target.width() * m_comparisonSplit;
            p.save();
            p.setClipRect(QRectF(target.left(), target.top(), x - target.left(), target.height()));
            p.drawImage(target, a);
            p.restore();
        } else if (m_comparisonEnabled) {
            // B is the actual current decoded image, never a delayed A or an old scaled B.
            p.setRenderHint(QPainter::SmoothPixmapTransform,true);
            p.drawImage(target,img);
        } else if (m_scaledKey == img.cacheKey() && m_scaled.size() == dev.size() && qFuzzyCompare(m_scaled.devicePixelRatio(), dpr)) {
            p.drawImage(target.topLeft(), m_scaled);
        } else {
            requestScaled(img, dev.size(), dpr);
            // Meanwhile: the previous picture if it fits (one picture late for
            // a few ms, e.g. in playback), else this one without smoothing.
            if (m_scaled.size() == dev.size() && qFuzzyCompare(m_scaled.devicePixelRatio(), dpr))
                p.drawImage(target.topLeft(), m_scaled);
            else
                p.drawImage(target, img);
        }
        const QRect src = sourceRect();
        const double sx = target.width() / img.width();
        const double sy = target.height() / img.height();

        // Dropout overlay (frame and split layouts).
        if (m_dropouts && m_frame && (m_picture == Picture::Frame || m_picture == Picture::SplitFields)) {
            p.setPen(QPen(QColor(255, 40, 40, 220), std::max(1.5, sy)));
            for (int fi = 0; fi < 2; ++fi) {
                const FieldPtr &field = fi == 0 ? m_frame->first : m_frame->second;
                if (!field)
                    continue;
                const bool isFirst = field->isFirstField;
                for (const DropoutSpan &d : field->dropouts) {
                    const int frameLine = (d.fieldLine - 1) * 2 + (isFirst ? 0 : 1);
                    int row = 0, rows = 1;
                    if (!rowsOfFrameLine(frameLine, &row, &rows))
                        continue;
                    const double y = row;
                    const double x0 = std::max(d.startx, src.left()) - src.left();
                    const double x1 = std::min(d.endx, src.right() + 1) - src.left();
                    if (x1 <= x0)
                        continue;
                    p.drawLine(QPointF(target.left() + x0 * sx, target.top() + (y + 0.5) * sy),
                               QPointF(target.left() + x1 * sx, target.top() + (y + 0.5) * sy));
                }
            }
        }
        // Active-area guides in full-frame range.
        if (m_guides && m_params.isValid() && m_range == Range::Full && m_picture == Picture::Frame) {
            int first, last;
            activeLines(m_params, &first, &last);
            p.setPen(QPen(QColor(80, 200, 255, 200), 1, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(target.left() + m_params.activeVideoStart * sx, target.top() + first * sy,
                              (m_params.activeVideoEnd - m_params.activeVideoStart) * sx, (last - first) * sy));
            p.setPen(QPen(QColor(255, 200, 80, 200), 1, Qt::DotLine));
            p.drawLine(QPointF(target.left() + m_params.colourBurstStart * sx, target.top()),
                       QPointF(target.left() + m_params.colourBurstStart * sx, target.bottom()));
            p.drawLine(QPointF(target.left() + m_params.colourBurstEnd * sx, target.top()),
                       QPointF(target.left() + m_params.colourBurstEnd * sx, target.bottom()));
        }
        int markRow = 0, markRows = 1;
        if (m_lineMarkerVisible && rowsOfFrameLine(m_hoverLine, &markRow, &markRows)) {
            const double y = markRow + (markRows - 1) / 2.0; // centre of the rows, as row y + 0.5 below
            if (y >= 0 && y < img.height()) {
                p.setPen(QPen(QColor(255, 255, 0, 120), 1));
                p.drawLine(QPointF(target.left(), target.top() + (y + 0.5) * sy),
                           QPointF(target.right(), target.top() + (y + 0.5) * sy));
            }
        }
        // Labels describe the actual pixels shown, including endpoint views.
        if (m_comparisonEnabled) {
            const QRectF visible=target.intersected(QRectF(rect()));
            auto badge=[&](const QString &text,bool right,QColor color) {
                const double w=p.fontMetrics().horizontalAdvance(text)+12;
                const QRectF r(right?visible.right()-w-6:visible.left()+6,visible.top()+6,w,23);
                p.fillRect(r,color);
                p.setPen(Qt::white);
                p.drawText(r,Qt::AlignCenter,text);
            };
            const QColor originalColor(35,55,80,230), modifiedColor(25,110,80,230);
            if (!m_beforeImage.isNull()) {
                const double x=target.left()+target.width()*m_comparisonSplit;
                if (m_comparisonSplit>0.0 && m_comparisonSplit<1.0) {
                    p.setPen(QPen(Qt::white,1.5));
                    p.drawLine(QPointF(x,target.top()),QPointF(x,target.bottom()));
                    p.setBrush(QColor(32,32,32,220));
                    p.drawEllipse(QPointF(x,target.center().y()),10,10);
                    p.drawText(QRectF(x-10,target.center().y()-10,20,20),Qt::AlignCenter,QStringLiteral("↔"));
                }
                if (m_comparisonSplit>0.0) badge(tr("A - Original"),false,originalColor);
                if (m_comparisonSplit<1.0) badge(tr("B - Modified"),true,modifiedColor);
            } else {
                badge(tr("B - Modified"),true,modifiedColor);
                if (!m_comparisonStatus.isEmpty()) {
                    const QRectF r(visible.left(),visible.bottom()-26,visible.width(),26);
                    p.fillRect(r,QColor(0,0,0,190));
                    p.setPen(Qt::white);
                    p.drawText(r,Qt::AlignCenter,m_comparisonStatus);
                }
            }
        }
        // Low-confidence badge.
        if (m_frame && m_frame->lowConfidence()) {
            const QString badge = tr("⚠ low sync confidence / decode faults");
            QFont f = font();
            f.setBold(true);
            p.setFont(f);
            const QRectF r(target.left() + 8, target.top() + 8, p.fontMetrics().horizontalAdvance(badge) + 16, 24);
            p.fillRect(r, QColor(200, 120, 20, 210));
            p.setPen(Qt::white);
            p.drawText(r, Qt::AlignCenter, badge);
        }
    }

    m_actionRect = QRect();
    if (!m_message.isEmpty()) {
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * 1.2);
        p.setFont(f);
        const QRect area = rect().adjusted(40, 0, -40, 0);
        const QRect br = p.fontMetrics().boundingRect(area, Qt::AlignCenter | Qt::TextWordWrap, m_message);
        QFont lf = font();
        lf.setPointSizeF(lf.pointSizeF() * 1.1);
        lf.setUnderline(true);
        const QFontMetrics lfm(lf);
        const int linkH = m_messageAction.isEmpty() ? 0 : lfm.height() + 10;
        const int linkW = m_messageAction.isEmpty() ? 0 : lfm.horizontalAdvance(m_messageAction);
        QRect box = br.adjusted(-16, -12, 16, 12 + linkH);
        if (linkW + 32 > box.width())
            box.adjust(-(linkW + 32 - box.width()) / 2, 0, (linkW + 32 - box.width() + 1) / 2, 0);
        box.translate(0, -linkH / 2);
        p.fillRect(box, QColor(0, 0, 0, 190));
        p.setPen(QColor(255, 210, 120));
        p.drawText(QRect(box.left(), box.top(), box.width(), box.height() - linkH), Qt::AlignCenter | Qt::TextWordWrap, m_message);
        if (!m_messageAction.isEmpty()) {
            p.setFont(lf);
            p.setPen(QColor(130, 190, 255));
            m_actionRect = QRect(box.center().x() - linkW / 2, box.bottom() - linkH - 2, linkW, lfm.height() + 4);
            p.drawText(m_actionRect, Qt::AlignCenter, m_messageAction);
        }
        p.setFont(font());
    }
}

int VideoView::frameLineOfRow(int row) const
{
    if (m_image.isNull() || row < 0)
        return -1;
    // As layout(): the first field (even frame lines) is fieldImage(parityFirst).
    const QRect src = sourceRect();
    const int h = src.height();
    const int parityFirst = src.top() % 2 == 0 ? 0 : 1;
    const int firstLines = std::max(1, (h - parityFirst + 1) / 2);
    auto line = [&](int parity, int fieldRow) {
        const int r = fieldRow * 2 + parity;
        return r < h ? src.top() + r : -1;
    };
    switch (m_picture) {
    case Picture::Frame:
        return row < h ? src.top() + row : -1;
    case Picture::SplitFields:
        if (row < firstLines)
            return line(parityFirst, row);
        if (row >= firstLines + 4)
            return line(1 - parityFirst, row - firstLines - 4);
        return -1; // the gap between the fields
    case Picture::FirstField:
        return line(parityFirst, row);
    case Picture::SecondField:
        return line(1 - parityFirst, row);
    case Picture::StretchedField:
        return line(parityFirst, row / 2);
    }
    return -1;
}

bool VideoView::rowsOfFrameLine(int frameLine, int *row, int *rows) const
{
    if (m_image.isNull() || frameLine < 0)
        return false;
    const QRect src = sourceRect();
    const int rel = frameLine - src.top();
    if (rel < 0 || rel >= src.height())
        return false;
    const int parityFirst = src.top() % 2 == 0 ? 0 : 1;
    const int firstLines = std::max(1, (src.height() - parityFirst + 1) / 2);
    const bool inFirst = rel % 2 == parityFirst;
    const int fieldRow = rel / 2;
    *rows = 1;
    switch (m_picture) {
    case Picture::Frame:
        *row = rel;
        return true;
    case Picture::SplitFields:
        *row = inFirst ? fieldRow : firstLines + 4 + fieldRow;
        return true;
    case Picture::FirstField:
        *row = fieldRow;
        return inFirst;
    case Picture::SecondField:
        *row = fieldRow;
        return !inFirst;
    case Picture::StretchedField:
        *row = fieldRow * 2;
        *rows = 2;
        return inFirst;
    }
    return false;
}

int VideoView::frameLineAt(const QPointF &pos) const
{
    if (m_image.isNull())
        return -1;
    const QImage img = layout();
    const QRectF target = targetRect(img.size());
    if (img.isNull() || !target.contains(pos))
        return -1;
    const int y = int((pos.y() - target.top()) / target.height() * img.height());
    return frameLineOfRow(std::clamp(y, 0, img.height() - 1));
}

void VideoView::setMarkedLine(int frameLine)
{
    frameLine = std::max(-1, frameLine);
    if (frameLine == m_hoverLine)
        return;
    m_hoverLine = frameLine;
    update();
}

void VideoView::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragComparison && (event->buttons() & Qt::LeftButton)) {
        const QRectF t = targetRect(layout().size());
        if (t.width() > 0) {
            setComparisonSplit((event->position().x() - t.left()) / t.width());
            update();
        }
        event->accept();
        return;
    }
    if (m_comparisonEnabled && !m_beforeImage.isNull()) {
        const QRectF t = targetRect(layout().size());
        const double x = t.left() + t.width() * m_comparisonSplit;
        if (t.contains(event->position()) && std::abs(event->position().x() - x) <= 12) {
            setCursor(Qt::SizeHorCursor);
            return;
        }
        unsetCursor();
    }
    if (!m_actionRect.isNull()) {
        if (m_actionRect.contains(event->position().toPoint()))
            setCursor(Qt::PointingHandCursor);
        else
            unsetCursor();
    }
    const int line = frameLineAt(event->position());
    // Dragging picks the line under the cursor; off the picture (or over the
    // gap between split fields) the line scope and the marker keep theirs.
    if (line >= 0 && line != m_hoverLine && (event->buttons() & Qt::LeftButton)) {
        m_hoverLine = line;
        emit frameLineClicked(line);
        update();
    }
    if (line >= 0)
        emit frameLineHovered(line);
}

void VideoView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_actionRect.contains(event->position().toPoint())) {
        emit messageActionClicked();
        return;
    }
    if (m_image.isNull() && m_message.isEmpty() && event->button() == Qt::LeftButton) {
        emit emptyClicked();
        return;
    }
    if (m_comparisonEnabled && !m_beforeImage.isNull() && event->button() == Qt::LeftButton) {
        const QRectF t = targetRect(layout().size());
        const double x = t.left() + t.width() * m_comparisonSplit;
        if (t.contains(event->position()) && std::abs(event->position().x() - x) <= 12) {
            m_dragComparison = true;
            setCursor(Qt::SizeHorCursor);
            event->accept();
            return;
        }
    }
    const int line = frameLineAt(event->position());
    if (line >= 0) {
        m_hoverLine = line;
        emit frameLineClicked(line);
        update();
    }
}

void VideoView::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_dragComparison && event->button() == Qt::LeftButton) {
        const QRectF t = targetRect(layout().size());
        if (t.width() > 0)
            setComparisonSplit((event->position().x() - t.left()) / t.width());
        m_dragComparison = false;
        unsetCursor();
        update();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void VideoView::wheelEvent(QWheelEvent *event)
{
    if (!(event->modifiers() & Qt::ControlModifier)) {
        event->ignore();
        return;
    }
    const QImage img = layout();
    const QRectF t = targetRect(img.size());
    double current = img.isNull() ? 1.0 : t.width() / std::max(1, img.width());
    current *= std::pow(1.15, event->angleDelta().y() / 120.0);
    m_zoom = std::clamp(current, 0.1, 8.0);
    update();
}
