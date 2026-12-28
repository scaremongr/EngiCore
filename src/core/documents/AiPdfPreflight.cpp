#include "AiPdfPreflight.h"

#include "AiPdfObjects.h"
#include "AiToolCancellation.h"

#include <QDateTime>
#include <QMutex>

using namespace AiPdfObjects;

namespace {

constexpr double kMaxForms = 1000000;                      // nested drawings shown on one page
constexpr double kMaxPageBytes = 512.0 * 1024.0 * 1024.0;  // commands of one page with all nested drawings

class Checker
{
public:
    explicit Checker(PdfFile &file) : f(file) {}

    QString fatal;
    QStringList badPages;

    void run()
    {
        for (int i = 0; i < f.pages().size() && fatal.isEmpty(); ++i) {
            if (AiToolCancellation::isCancelled()) {
                fatal = QStringLiteral("Чтение PDF остановлено пользователем.");
                return;
            }
            const PageNode &page = f.pages().at(i);
            QList<PdfObj> parts;
            const PdfObj contents = f.get(page.dict, "Contents");
            if (contents.type == PdfObj::Stream) parts.append(contents);
            for (const PdfObj &c : contents.array) parts.append(f.resolve(c));
            Cost total;
            QByteArray body;
            bool bad = false;
            for (const PdfObj &c : parts) {
                bool ok = true;
                const QByteArray data = f.decode(c, &ok);
                if (!ok && c.type == PdfObj::Stream) {
                    bad = true;
                    if (f.tooLarge()) {
                        fatal = QStringLiteral("страница %1 распаковывается больше чем в %2 МБ").arg(i + 1).arg(kMaxStreamBytes / (1024 * 1024));
                        return;
                    }
                }
                body += data;
                body += '\n';
            }
            if (bad) badPages.append(QString::number(i + 1));
            total.bytes = body.size();
            add(total, body, page.resources, 0);
            if (!fatal.isEmpty()) return;
            if (total.forms > kMaxForms || total.bytes > kMaxPageBytes) {
                fatal = QStringLiteral("на странице %1 вложенные друг в друга рисунки разворачиваются в слишком большое число элементов").arg(i + 1);
            }
        }
    }

private:
    struct Cost { double forms = 0; double bytes = 0; };

    /// Adds what the drawings shown by `body` cost. Only drawings that hold other drawings are read.
    void add(Cost &total, const QByteArray &body, const PdfObj &resources, int depth)
    {
        const PdfObj xobjects = f.get(resources, "XObject");
        for (auto it = xobjects.dict.constBegin(); it != xobjects.dict.constEnd() && fatal.isEmpty(); ++it) {
            const PdfObj form = f.resolve(it.value());
            if (form.type != PdfObj::Stream || !f.get(form, "Subtype").isName("Form")) continue;
            const QByteArray call = '/' + it.key();
            int shown = 0;
            for (qsizetype p = body.indexOf(call); p >= 0; p = body.indexOf(call, p + call.size())) {
                qsizetype q = p + call.size();
                const qsizetype from = q;
                while (q < body.size() && PdfLexer::isSpace(body.at(q))) ++q;
                if (q > from && body.mid(q, 2) == "Do") ++shown;
            }
            if (shown == 0) continue;
            const Cost one = costOf(int(it.value().num), form, resources, depth + 1);
            total.forms += shown * (1 + one.forms);
            total.bytes += shown * one.bytes;
        }
    }

    Cost costOf(int id, const PdfObj &form, const PdfObj &outer, int depth)
    {
        const auto known = m_known.constFind(id);
        if (known != m_known.constEnd()) return *known;
        if (m_open.contains(id)) {
            fatal = QStringLiteral("рисунок (объект %1) вложен сам в себя").arg(id);
            return {};
        }
        if (depth > 40) {
            fatal = QStringLiteral("рисунки вложены друг в друга больше 40 раз");
            return {};
        }
        Cost cost;
        cost.bytes = form.bytes.size();
        const PdfObj own = f.get(form, "Resources");
        const PdfObj &resources = own.hasDict() ? own : outer;
        const PdfObj xobjects = f.get(resources, "XObject");
        const bool nested = std::any_of(xobjects.dict.constBegin(), xobjects.dict.constEnd(), [this](const PdfObj &x) {
            return f.get(f.resolve(x), "Subtype").isName("Form");
        });
        if (nested || form.bytes.size() > 256 * 1024) {
            m_open.insert(id);
            const QByteArray body = f.decode(form);
            if (f.tooLarge()) fatal = QStringLiteral("рисунок (объект %1) распаковывается больше чем в %2 МБ").arg(id).arg(kMaxStreamBytes / (1024 * 1024));
            cost.bytes = body.size();
            add(cost, body, resources, depth);
            m_open.remove(id);
        }
        m_known.insert(id, cost);
        return cost;
    }

    PdfFile &f;
    QHash<int, Cost> m_known;
    QSet<int> m_open;
};

AiPdfPreflight inspect(const QString &path)
{
    AiPdfPreflight out;
    QFile raw(path);
    // Larger files are scans; reading them twice costs more than the check is worth.
    if (!raw.open(QIODevice::ReadOnly) || raw.size() > 512LL * 1024 * 1024) return out;
    PdfFile file;
    QString err;
    const bool opened = file.openData(raw.readAll(), QFileInfo(path).fileName(), err);
    QString why;
    if (file.cyclicPages()) {
        why = QStringLiteral("список страниц ссылается сам на себя");
    } else if (opened) {
        Checker checker(file);
        checker.run();
        why = checker.fatal;
        if (!checker.badPages.isEmpty()) {
            const int shown = 30;
            out.warnings.append(QStringLiteral("Содержимое страниц PDF повреждено: %1%2. Текст и рисунок этих страниц неполны.")
                                    .arg(checker.badPages.mid(0, shown).join(QStringLiteral(", ")),
                                         checker.badPages.size() > shown ? QStringLiteral(" и ещё %1").arg(checker.badPages.size() - shown) : QString()));
        }
        if (file.damaged()) out.warnings.append(QStringLiteral("Файл PDF повреждён или обрезан: часть страниц, надписей или рисунков может отсутствовать."));
    }
    if (!why.isEmpty()) out.fatal = QStringLiteral("PDF «%1» повреждён или создан так, что его нельзя открыть без сбоя: %2. Файл не прочитан.").arg(QFileInfo(path).fileName(), why);
    return out;
}

} // namespace

AiPdfPreflight AiPdfPreflight::check(const QString &path)
{
    static QMutex mutex;
    static QList<QPair<QString, AiPdfPreflight>> recent;
    const QFileInfo fi(path);
    const QString key = QStringLiteral("%1|%2|%3").arg(fi.absoluteFilePath()).arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch());
    {
        QMutexLocker lock(&mutex);
        for (const auto &r : std::as_const(recent)) if (r.first == key) return r.second;
    }
    const AiPdfPreflight result = inspect(path);
    if (!AiToolCancellation::isCancelled()) {
        QMutexLocker lock(&mutex);
        recent.prepend({key, result});
        while (recent.size() > 16) recent.removeLast();
    }
    return result;
}
