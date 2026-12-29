#include <QApplication>
#include <QFont>
#include <QKeyEvent>
#include <QPainter>
#include <QStringList>
#include <QTimerEvent>
#include <QUdpSocket>
#include <QWidget>

#include <deque>

#include "waveform_shm.h"
#include "waveform_udp.h"

class WaveformView : public QWidget
{
public:
    WaveformView(bool demo, bool udp)
        : name_(demo ? WAVEFORM_DEMO_NAME : WAVEFORM_NAME), udp_(udp),
          connected_(false), idleTicks_(0), windowMs_(2000)
    {
        reader_.fd = -1;
        reader_.ring = NULL;
        setWindowTitle(tr("DM8168 RPE Waveforms"));
        setMinimumSize(480, 360);
        resize(880, 560);
        setFocusPolicy(Qt::StrongFocus);
        if (udp_)
            socket_.bind(QHostAddress(QLatin1String("0.0.0.0")), WAVEFORM_PORT);
        startTimer(50);
    }

    ~WaveformView()
    {
        waveform_close_reader(&reader_);
    }

protected:
    void keyPressEvent(QKeyEvent *event)
    {
        switch (event->key()) {
        case Qt::Key_1: windowMs_ = 2000; break;
        case Qt::Key_2: windowMs_ = 200; break;
        case Qt::Key_3: windowMs_ = 50; break;
        case Qt::Key_4: windowMs_ = 5; break;
        default: QWidget::keyPressEvent(event); return;
        }
        update();
        event->accept();
    }

    void timerEvent(QTimerEvent *)
    {
        if (udp_) {
            readUdp();
            return;
        }
        const int state = waveform_poll_reader(&reader_, name_);
        bool changed = connected_ != (state != 0) || state == 1;
        connected_ = state != 0;
        if (state < 2)
            history_.clear();

        WaveformBlock block;
        /* Bound work per tick even if the producer continues to publish. */
        for (unsigned int i = 0; connected_ && i < WAVEFORM_SLOTS; ++i) {
            if (!waveform_pop(reader_.ring, &block))
                break;
            WaveformEnvelope envelope;
            waveform_envelope(&envelope, block.sequence, block.input, block.output);
            addEnvelope(envelope);
            changed = true;
        }
        if (changed)
            update();
    }

    void paintEvent(QPaintEvent *)
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor("#f4f7fb"));
        painter.setPen(QColor("#172b44"));
        QFont titleFont = font();
        titleFont.setPointSize(15);
        titleFont.setBold(true);
        painter.setFont(titleFont);
        painter.drawText(QRect(16, 12, width() - 32, 24),
                         Qt::AlignLeft | Qt::AlignVCenter, tr("DM8168 audio"));
        painter.setFont(font());
        QString status = tr("Waiting for waveform source");
        if (udp_) {
            status = socket_.state() == QAbstractSocket::BoundState
                ? tr("Listening on UDP %1").arg(WAVEFORM_PORT)
                : tr("UDP bind failed: %1").arg(socket_.errorString());
        }
        if (connected_) {
            status = history_.empty()
                ? tr("Connected, waiting for samples")
                : tr("44.1 kHz  |  Block %1").arg(history_.back().sequence);
        }
        painter.drawText(QRect(16, 38, width() - 32, 20),
                         Qt::AlignLeft | Qt::AlignVCenter, status);

        const int rowHeight = (height() - 110) / 3;
        drawLane(painter, 0, 66, rowHeight, tr("Input - Mono"), QColor("#426274"));
        drawLane(painter, 1, 66 + rowHeight, rowHeight,
                 tr("Rendered - Left"), QColor("#2266b8"));
        drawLane(painter, 2, 66 + 2 * rowHeight, rowHeight,
                 tr("Rendered - Right"), QColor("#be4f41"));
        painter.setPen(QColor("#42566d"));
        const QRect timeline(16, 66 + 3 * rowHeight, width() - 32, 18);
        painter.drawText(timeline, Qt::AlignLeft, tr("-%1 ms").arg(windowMs_));
        painter.drawText(timeline, Qt::AlignHCenter, tr("-%1 ms").arg(windowMs_ / 2.0));
        painter.drawText(timeline, Qt::AlignRight, tr("Now"));
        painter.drawText(timeline.translated(0, 19), Qt::AlignHCenter,
                         tr("1: 2 s    2: 200 ms    3: 50 ms    4: 5 ms"));
    }

private:
    enum { WindowBuckets = 2 * WAVEFORM_RATE * WAVEFORM_BUCKETS / WAVEFORM_FRAMES,
           HistoryBlocks = (WindowBuckets + WAVEFORM_BUCKETS - 1) / WAVEFORM_BUCKETS };

    void addEnvelope(const WaveformEnvelope &data)
    {
        if (!history_.empty() && data.sequence != history_.back().sequence + 1u)
            history_.clear();
        history_.push_back(data);
        if (history_.size() > HistoryBlocks)
            history_.pop_front();
    }

    void readUdp()
    {
        uint8_t packet[WAVEFORM_PACKET_BYTES + 1];
        bool received = false;
        for (unsigned int i = 0; i < WAVEFORM_SLOTS && socket_.hasPendingDatagrams(); ++i) {
            const qint64 count = socket_.readDatagram(reinterpret_cast<char *>(packet),
                                                      sizeof(packet));
            WaveformEnvelope data;
            if (count < 0 || !waveform_decode(&data, packet, static_cast<size_t>(count)))
                continue;
            addEnvelope(data);
            received = true;
        }
        if (received) {
            connected_ = true;
            idleTicks_ = 0;
            update();
        } else if (connected_ && ++idleTicks_ >= 20) {
            connected_ = false;
            history_.clear();
            update();
        }
    }

    void drawLane(QPainter &painter, int channel, int y, int height,
                  const QString &label, const QColor &color) const
    {
        const QRect plot(16, y + 23, width() - 32, height - 29);
        const int center = plot.center().y();
        const int scale = (plot.height() - 4) / 2;
        painter.setPen(QColor("#172b44"));
        painter.drawText(QRect(16, y, plot.width(), 21), Qt::AlignLeft, label);
        painter.fillRect(plot, Qt::white);
        painter.setPen(QColor("#e0e6ee"));
        painter.drawLine(plot.left(), center, plot.right(), center);
        painter.drawLine(plot.center().x(), plot.top(), plot.center().x(), plot.bottom());
        painter.setPen(color);

        const int visibleBuckets = qMax(1, int(windowMs_ * WAVEFORM_RATE *
                                              WAVEFORM_BUCKETS / (1000 * WAVEFORM_FRAMES)));
        const int offset = static_cast<int>(history_.size() * WAVEFORM_BUCKETS) - visibleBuckets;
        for (int x = 0; x < plot.width(); ++x) {
            const int begin = qMax(0, offset + x * visibleBuckets / plot.width());
            const int end = offset + ((x + 1) * visibleBuckets + plot.width() - 1) / plot.width();
            if (begin >= end)
                continue;
            int lo = 32767;
            int hi = -32768;
            for (int i = begin; i < end; ++i) {
                const WaveformEnvelope &block = history_[i / WAVEFORM_BUCKETS];
                const WaveformPeak &peak = block.peaks[channel][i % WAVEFORM_BUCKETS];
                lo = qMin(lo, int(peak.low));
                hi = qMax(hi, int(peak.high));
            }
            painter.drawLine(plot.left() + x, center - hi * scale / 32768,
                             plot.left() + x, center - lo * scale / 32768);
        }
    }

    const char *name_;
    WaveformReader reader_;
    QUdpSocket socket_;
    bool udp_;
    bool connected_;
    int idleTicks_;
    int windowMs_;
    std::deque<WaveformEnvelope> history_;
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    const QStringList arguments = app.arguments();
    WaveformView view(arguments.contains(QLatin1String("--demo")),
                      arguments.contains(QLatin1String("--udp")));
    view.show();
    return app.exec();
}
