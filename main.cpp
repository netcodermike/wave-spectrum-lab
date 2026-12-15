#include <QtWidgets>
#include <algorithm>
#include <cmath>
#include <complex>
#include <stdexcept>
#include <vector>

constexpr int maxFrames = 4096;
constexpr qint64 maxFileBytes = 32 * 1024 * 1024;
constexpr double tau = 6.2831853071795864769;

struct Wave {
    quint32 sampleRate;
    std::vector<double> samples;
};

quint32 readLE(const QByteArray &bytes, qsizetype offset, int size)
{
    quint32 value = 0;
    for (int byte = 0; byte < size; ++byte)
        value |= quint32(quint8(bytes[offset + byte])) << (byte * 8);
    return value;
}

Wave readWave(const QByteArray &bytes)
{
    if (bytes.size() < 12 || bytes.first(4) != "RIFF" || bytes.sliced(8, 4) != "WAVE")
        throw std::runtime_error("Expected a RIFF/WAVE file.");
    const qint64 declaredEnd = 8 + qint64(readLE(bytes, 4, 4));
    if (declaredEnd < 12 || declaredEnd > bytes.size())
        throw std::runtime_error("Invalid RIFF size.");
    const auto end = qsizetype(declaredEnd);

    quint32 channels = 0, sampleRate = 0, alignment = 0;
    qsizetype dataStart = 0, dataSize = 0;
    for (qsizetype pos = 12; pos < end;) {
        if (end - pos < 8)
            throw std::runtime_error("Truncated WAV chunk header.");
        const auto name = bytes.sliced(pos, 4);
        const quint32 size = readLE(bytes, pos + 4, 4);
        const qint64 next = qint64(pos) + 8 + size + (size % 2);
        const qsizetype body = pos + 8;
        if (next > end)
            throw std::runtime_error("Truncated WAV chunk or missing padding.");

        if (name == "fmt ") {
            if (channels || size < 16 || readLE(bytes, body, 2) != 1 || readLE(bytes, body + 14, 2) != 16)
                throw std::runtime_error("Use a single 16-bit PCM format.");
            channels = readLE(bytes, body + 2, 2);
            sampleRate = readLE(bytes, body + 4, 4);
            alignment = readLE(bytes, body + 12, 2);
            if ((channels != 1 && channels != 2) || !sampleRate || alignment != channels * 2 ||
                quint64(readLE(bytes, body + 8, 4)) != quint64(sampleRate) * alignment)
                throw std::runtime_error("Invalid mono/stereo PCM format or sample rate.");
        } else if (name == "data") {
            if (dataStart)
                throw std::runtime_error("Use a single PCM data chunk.");
            dataStart = body;
            dataSize = size;
        }
        pos = qsizetype(next);
    }
    if (!channels || !dataStart || dataSize % alignment)
        throw std::runtime_error("Missing or incomplete PCM frames.");

    const auto frames = int(std::min<qsizetype>(dataSize / alignment, maxFrames));
    if (frames < 4)
        throw std::runtime_error("At least four PCM frames are required.");
    Wave wave{sampleRate, {}};
    wave.samples.reserve(frames);
    for (int frame = 0; frame < frames; ++frame) {
        double sum = 0;
        const qsizetype offset = dataStart + frame * alignment;
        for (quint32 channel = 0; channel < channels; ++channel) {
            const int value = int(readLE(bytes, offset + channel * 2, 2));
            sum += (value >= 32768 ? value - 65536 : value) / 32768.0;
        }
        wave.samples.push_back(sum / channels);
    }
    return wave;
}

struct Spectrum {
    std::vector<double> magnitude;
    double binHz;
    qsizetype frames;

    int peakBin() const
    {
        return int(std::max_element(magnitude.begin(), magnitude.end()) - magnitude.begin());
    }
};

Spectrum analyze(const Wave &wave)
{
    const int frames = int(wave.samples.size());
    int length = 4;
    while (length < frames)
        length *= 2;

    std::vector<std::complex<double>> transform(length);
    double windowGain = 0;
    for (int i = 0; i < frames; ++i) {
        const double window = .5 - .5 * std::cos(tau * i / (frames - 1));
        transform[i] = wave.samples[i] * window;
        windowGain += window;
    }

    for (int i = 1, reversed = 0; i < length; ++i) {
        int bit = length / 2;
        while (reversed & bit) {
            reversed ^= bit;
            bit /= 2;
        }
        reversed ^= bit;
        if (i < reversed)
            std::swap(transform[i], transform[reversed]);
    }
    for (int groupSize = 2; groupSize <= length; groupSize *= 2) {
        const auto step = std::polar(1., -tau / groupSize);
        const int half = groupSize / 2;
        for (int start = 0; start < length; start += groupSize) {
            std::complex<double> phase(1, 0);
            for (int i = 0; i < half; ++i) {
                const auto even = transform[start + i];
                const auto odd = phase * transform[start + i + half];
                transform[start + i] = even + odd;
                transform[start + i + half] = even - odd;
                phase *= step;
            }
        }
    }

    Spectrum result{{}, double(wave.sampleRate) / length, frames};
    result.magnitude.reserve(length / 2 + 1);
    for (int bin = 0; bin <= length / 2; ++bin) {
        const double factor = (bin == 0 || bin == length / 2) ? 1 : 2;
        result.magnitude.push_back(std::abs(transform[bin]) * factor / windowGain);
    }
    return result;
}

QString frequencyLabel(double frequency)
{
    return QString::number(frequency, 'g', 5) + " Hz";
}

QImage renderSpectrum(const Spectrum &spectrum)
{
    QImage image(1024, 500, QImage::Format_RGB32);
    image.fill(QColor("#122336"));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF plot(72, 42, 922, 405);
    const auto yAt = [&](double db) { return plot.top() + (-db / 90) * plot.height(); };
    for (int db = 0; db >= -90; db -= 15) {
        const double y = yAt(db);
        painter.setPen(QColor("#365063"));
        painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        painter.setPen(QColor("#d8e6f4"));
        painter.drawText(QRectF(8, y - 9, 58, 18), Qt::AlignRight | Qt::AlignVCenter, QString::number(db));
    }
    painter.drawText(QPointF(20, 25), "dBFS");

    const int lastBin = int(spectrum.magnitude.size()) - 1;
    const double nyquist = lastBin * spectrum.binHz;
    for (int division = 0; division <= 4; ++division) {
        const double x = plot.left() + plot.width() * division / 4;
        painter.setPen(QColor("#365063"));
        painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        painter.setPen(QColor("#d8e6f4"));
        const double labelLeft = std::clamp(x - 55, 0., double(image.width() - 110));
        painter.drawText(QRectF(labelLeft, plot.bottom() + 8, 110, 24), Qt::AlignCenter,
                         frequencyLabel(nyquist * division / 4));
    }

    QPolygonF trace;
    trace.reserve(lastBin + 1);
    for (int bin = 0; bin <= lastBin; ++bin) {
        const double db = std::clamp(20 * std::log10(std::max(1e-9, spectrum.magnitude[bin])), -90., 0.);
        trace << QPointF(plot.left() + double(bin) / lastBin * plot.width(), yAt(db));
    }
    painter.setPen(QPen(QColor("#74dfbb"), 1.8));
    painter.drawPolyline(trace);
    const int peak = spectrum.peakBin();
    if (spectrum.magnitude[peak] > 0.0000316228) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#f5c474"));
        painter.drawEllipse(trace[peak], 5, 5);
    }
    return image;
}

QByteArray testWave()
{
    QByteArray bytes("RIFF", 4);
    const auto append = [&](quint32 value, int count) {
        for (int i = 0; i < count; ++i)
            bytes.append(char((value >> (8 * i)) & 255));
    };
    constexpr quint32 frames = 4096;
    constexpr quint32 dataSize = frames * 4;
    append(48 + dataSize, 4);
    bytes += "WAVEJUNK";
    append(3, 4);
    bytes.append("abc\0", 4);
    bytes += "fmt ";
    append(16, 4);
    append(1, 2);
    append(2, 2);
    append(16384, 4);
    append(65536, 4);
    append(4, 2);
    append(16, 2);
    bytes += "data";
    append(dataSize, 4);
    for (quint32 frame = 0; frame < frames; ++frame) {
        const auto sample = int(16384 * std::sin(tau * 125 * frame / frames));
        append(quint32(sample), 2);
        append(quint32(sample), 2);
    }
    return bytes;
}

bool selfTest()
{
    const auto bytes = testWave();
    const auto wave = readWave(bytes);
    const auto spectrum = analyze(wave);
    if (wave.sampleRate != 16384 || spectrum.frames != 4096 || spectrum.binHz != 4 ||
        spectrum.peakBin() != 125 || std::abs(spectrum.magnitude[125] - .5) > .001)
        return false;
    for (const auto &bad : {bytes.chopped(1), QByteArray("bad"), bytes.first(23)}) {
        try {
            readWave(bad);
            return false;
        } catch (const std::runtime_error &) {
        }
    }
    const auto silent = analyze(Wave{22050, std::vector<double>(65, 0)});
    return silent.peakBin() == 0 && silent.magnitude[0] == 0 && silent.magnitude.size() == 65;
}

int main(int argc, char **argv)
{
    if (argc == 2 && QString(argv[1]) == "--self-test") {
        QCoreApplication app(argc, argv);
        return selfTest() ? 0 : 1;
    }

    QApplication app(argc, argv);
    QWidget window;
    window.setWindowTitle("Wave Spectrum Lab");
    window.resize(1000, 660);
    auto layout = new QVBoxLayout(&window);
    layout->addWidget(new QLabel("Analyze the first 4096 frames of a 16-bit mono or stereo PCM WAV."));
    auto controls = new QHBoxLayout;
    auto input = new QLineEdit;
    input->setPlaceholderText("Path to PCM WAV");
    input->setAccessibleName("WAV path");
    controls->addWidget(input, 1);
    auto browse = new QPushButton("&Browse…");
    controls->addWidget(browse);
    auto analyzeButton = new QPushButton("&Analyze");
    controls->addWidget(analyzeButton);
    auto exportButton = new QPushButton("Export &PNG");
    exportButton->setEnabled(false);
    controls->addWidget(exportButton);
    layout->addLayout(controls);
    auto status = new QLabel("Choose a WAV file to see its frequency spectrum.");
    layout->addWidget(status);
    auto preview = new QLabel;
    preview->setAlignment(Qt::AlignCenter);
    layout->addWidget(preview, 1);

    QImage image;
    const auto updateSpectrum = [&] {
        try {
            QFile file(input->text());
            if (!file.open(QIODevice::ReadOnly) || file.size() > maxFileBytes)
                throw std::runtime_error("Unreadable or >32 MiB WAV file.");
            const auto bytes = file.read(maxFileBytes + 1);
            if (bytes.size() > maxFileBytes || file.error() != QFile::NoError)
                throw std::runtime_error("Unreadable or >32 MiB WAV file.");
            const auto wave = readWave(bytes);
            const auto spectrum = analyze(wave);
            image = renderSpectrum(spectrum);
            preview->setPixmap(QPixmap::fromImage(image).scaledToWidth(940, Qt::SmoothTransformation));
            const int peak = spectrum.peakBin();
            const QString peakText = spectrum.magnitude[peak] > 0.0000316228
                ? QString("Peak %1").arg(frequencyLabel(peak * spectrum.binHz))
                : QString("No peak above -90 dBFS");
            status->setText(QString("%1 sample rate  ·  %2 frames  ·  %3")
                                .arg(frequencyLabel(wave.sampleRate)).arg(spectrum.frames).arg(peakText));
            exportButton->setEnabled(true);
        } catch (const std::exception &error) {
            QMessageBox::warning(&window, "Input", error.what());
        }
    };
    QObject::connect(browse, &QPushButton::clicked, [&] {
        const auto path = QFileDialog::getOpenFileName(&window, "Open a WAV file", {}, "Audio (*.wav)");
        if (!path.isEmpty()) {
            input->setText(path);
            updateSpectrum();
        }
    });
    QObject::connect(analyzeButton, &QPushButton::clicked, updateSpectrum);
    QObject::connect(input, &QLineEdit::returnPressed, updateSpectrum);
    QObject::connect(exportButton, &QPushButton::clicked, [&] {
        const auto path = QFileDialog::getSaveFileName(&window, "Export spectrum", {}, "PNG (*.png)");
        if (!path.isEmpty() && !image.save(path, "PNG"))
            QMessageBox::warning(&window, "Export", "Could not write PNG.");
    });
    window.show();
    return app.exec();
}
