#define QT_NO_KEYWORDS
#include "AiWindowsOcr.h"

#include <QMutex>
#include <QMutexLocker>
#include <QSemaphore>
#include <QSharedPointer>
#include <QStringList>
#include <thread>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Security.Cryptography.h>
#include <winrt/Windows.Storage.Streams.h>

namespace {

QMutex &winRtOcrMutex()
{
    static QMutex m;
    return m;
}

winrt::Windows::Media::Ocr::OcrEngine createBestOcrEngine(QString &usedLangOut)
{
    using namespace winrt::Windows::Globalization;
    using namespace winrt::Windows::Media::Ocr;

    // 1. Prefer Russian explicitly (engineering docs in VProject are primarily Russian)
    try {
        const auto avail = OcrEngine::AvailableRecognizerLanguages();
        for (const auto &lang : avail) {
            const QString tag = QString::fromWCharArray(lang.LanguageTag().c_str());
            if (tag.startsWith(QStringLiteral("ru"), Qt::CaseInsensitive)) {
                if (auto eng = OcrEngine::TryCreateFromLanguage(lang)) {
                    usedLangOut = tag;
                    return eng;
                }
            }
        }
    } catch (...) {
    }

    // 2. Fall back to user profile languages
    try {
        if (auto eng = OcrEngine::TryCreateFromUserProfileLanguages()) {
            usedLangOut = QString::fromWCharArray(eng.RecognizerLanguage().LanguageTag().c_str());
            return eng;
        }
    } catch (...) {
    }

    // 3. Fall back to any installed OCR language
    try {
        const auto avail = OcrEngine::AvailableRecognizerLanguages();
        for (const auto &lang : avail) {
            if (auto eng = OcrEngine::TryCreateFromLanguage(lang)) {
                usedLangOut = QString::fromWCharArray(lang.LanguageTag().c_str());
                return eng;
            }
        }
    } catch (...) {
    }

    return nullptr;
}

} // namespace
#endif

bool AiWindowsOcr::isAvailable(QString *languagesOut)
{
#ifdef Q_OS_WIN
    QMutexLocker guard(&winRtOcrMutex());
    struct State {
        QSemaphore done;
        bool ok = false;
        QString langs;
    };
    auto st = QSharedPointer<State>::create();

    std::thread([st]() {
        bool inited = false;
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            inited = true;
            {
                QStringList tags;
                const auto avail = winrt::Windows::Media::Ocr::OcrEngine::AvailableRecognizerLanguages();
                for (const auto &l : avail) {
                    tags.append(QString::fromWCharArray(l.LanguageTag().c_str()));
                }
                st->langs = tags.join(QStringLiteral(", "));
                st->ok = !tags.isEmpty();
            }
        } catch (...) {
            st->ok = false;
        }
        if (inited) {
            winrt::clear_factory_cache();
            winrt::uninit_apartment();
        }
        st->done.release();
    }).detach();

    st->done.tryAcquire(1, 5000);
    if (languagesOut) *languagesOut = st->langs;
    return st->ok;
#else
    if (languagesOut) languagesOut->clear();
    return false;
#endif
}

bool AiWindowsOcr::recognizeImage(const QImage &image,
                                  QString &outText,
                                  QString *usedLanguage,
                                  QString *errOut)
{
    outText.clear();
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        if (errOut) *errOut = QStringLiteral("Пустое изображение для OCR.");
        return false;
    }

#ifdef Q_OS_WIN
    QMutexLocker guard(&winRtOcrMutex());

    // Windows.Media.Ocr works best up to ~2500 px and accepts Rgba8 / Bgra8 buffers.
    QImage prepared = image;
    constexpr int kMaxOcrDim = 2500;
    if (prepared.width() > kMaxOcrDim || prepared.height() > kMaxOcrDim) {
        prepared = prepared.scaled(kMaxOcrDim, kMaxOcrDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    if (prepared.format() != QImage::Format_RGBA8888) {
        prepared = prepared.convertToFormat(QImage::Format_RGBA8888);
    }

    const int width = prepared.width();
    const int height = prepared.height();
    QByteArray rgba;
    rgba.resize(width * height * 4);
    for (int y = 0; y < height; ++y) {
        memcpy(rgba.data() + y * width * 4, prepared.constScanLine(y), static_cast<size_t>(width * 4));
    }

    struct OcrState {
        QSemaphore done;
        bool ok = false;
        QString text;
        QString lang;
        QString err;
    };
    auto st = QSharedPointer<OcrState>::create();

    std::thread([st, rgba, width, height]() {
        bool inited = false;
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            inited = true;
            {
                QString langTag;
                auto engine = createBestOcrEngine(langTag);
                if (!engine) {
                    st->err = QStringLiteral("На этом ПК не установлены языковые пакеты Windows OCR (при наличии Vision у модели изображение передаётся напрямую; в текстовом режиме распознать растровый скан невозможно).");
                } else {
                    const auto *ptr = reinterpret_cast<const uint8_t *>(rgba.constData());
                    winrt::array_view<const uint8_t> view(ptr, ptr + rgba.size());
                    auto ibuf = winrt::Windows::Security::Cryptography::CryptographicBuffer::CreateFromByteArray(view);
                    auto bmp = winrt::Windows::Graphics::Imaging::SoftwareBitmap::CreateCopyFromBuffer(
                        ibuf,
                        winrt::Windows::Graphics::Imaging::BitmapPixelFormat::Rgba8,
                        width,
                        height,
                        winrt::Windows::Graphics::Imaging::BitmapAlphaMode::Premultiplied);

                    auto result = engine.RecognizeAsync(bmp).get();
                    QStringList lines;
                    for (const auto &line : result.Lines()) {
                        const QString lt = QString::fromWCharArray(line.Text().c_str()).trimmed();
                        if (!lt.isEmpty()) {
                            lines.append(lt);
                        }
                    }
                    st->text = lines.join(QChar('\n'));
                    st->lang = langTag;
                    st->ok = true;
                }
            }
        } catch (const winrt::hresult_error &e) {
            st->err = QStringLiteral("Ошибка Windows OCR (0x%1): %2")
                          .arg(static_cast<unsigned long>(e.code().value), 8, 16, QChar('0'))
                          .arg(QString::fromWCharArray(e.message().c_str()));
        } catch (...) {
            st->err = QStringLiteral("Неизвестная ошибка Windows OCR.");
        }
        if (inited) {
            winrt::clear_factory_cache();
            winrt::uninit_apartment();
        }
        st->done.release();
    }).detach();

    if (!st->done.tryAcquire(1, 20000)) {
        if (errOut) *errOut = QStringLiteral("Превышено время ожидания Windows OCR (20 с).");
        return false;
    }

    if (usedLanguage) *usedLanguage = st->lang;
    if (!st->ok) {
        if (errOut) *errOut = st->err;
        return false;
    }
    outText = st->text;
    return true;
#else
    if (errOut) *errOut = QStringLiteral("Windows OCR доступен только в Windows.");
    return false;
#endif
}
